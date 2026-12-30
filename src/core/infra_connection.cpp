#include "quesail/infra_connection.hpp"
#include "quesail/i18n.hpp"
#include "quesail/comm_tools.hpp"
#include "quesail/k8s_ldap_tools.hpp"
#include "quesail/object_storage.hpp"
#include "object_storage_extended.hpp"
#include "quesail/smb_client.hpp"
#include "quesail/sftp_storage_client.hpp"
#include "quesail/tracing_workbench.hpp"
#include "quesail/schema_registry.hpp"
#include "quesail/oci_registry.hpp"
#include "quesail/lakehouse_ai_workbench.hpp"
#include "quesail/cloud_table_client.hpp"
#include "quesail/workflow_scheduler.hpp"
#include "quesail/unity_catalog.hpp"
#include "quesail/cloud_platform_client.hpp"
#include "quesail/obs_ops_client.hpp"
#include "quesail/api_gateway_client.hpp"
#include "quesail/devops_platform_client.hpp"
#include "quesail/vespa_client.hpp"
#include "quesail/dgraph_client.hpp"
#include "quesail/tikv_pd_client.hpp"
#include "quesail/emqx_client.hpp"
#include "quesail/jenkins_client.hpp"
#include "docker_tools.hpp"
#include "api_client_tools.hpp"
#include "remote_desktop_tools.hpp"

#include <QBuffer>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSslError>
#include <QProcess>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryFile>
#include <QTimer>
#include <QXmlStreamReader>

namespace quesail {
namespace {

bool cancelled(const Cancellation &cancel) {
    return cancel && cancel->load();
}

struct HttpCallResult {
    int statusCode = 0;
    QByteArray body;
    QString serverHeader;
    QString error;
    bool cancelled = false;
};

QString extractS3XmlError(const QByteArray &xml) {
    QXmlStreamReader reader(xml);
    QString code, message;
    while (!reader.atEnd()) {
        reader.readNext();
        if (reader.isStartElement()) {
            const auto name = reader.name();
            if (name == QLatin1String("Code")) code = reader.readElementText().trimmed();
            else if (name == QLatin1String("Message")) message = reader.readElementText().trimmed();
        }
    }
    if (!code.isEmpty() && !message.isEmpty()) return QStringLiteral("%1: %2").arg(code, message);
    if (!message.isEmpty()) return message;
    if (!code.isEmpty()) return code;
    return {};
}

HttpCallResult runSignedS3Request(const ObjectStorageProfile &s3, const QByteArray &method,
                                    const QString &bucket, const QString &objectKey,
                                    const QMap<QString, QString> &queryParams,
                                    const Cancellation &cancel) {
    HttpCallResult out;
    if (cancelled(cancel)) {
        out.cancelled = true;
        return out;
    }

    const SignedS3Request signedReq = signS3Request(s3, method, bucket, objectKey, queryParams);
    if (!signedReq.url.isValid()) {
        out.error = QStringLiteral("对象存储请求 URL 无效");
        return out;
    }

    QNetworkAccessManager nam;
    QNetworkRequest req(signedReq.url);
    req.setTransferTimeout(8000);
    for (auto it = signedReq.headers.cbegin(); it != signedReq.headers.cend(); ++it) {
        req.setRawHeader(it.key(), it.value());
    }

    QNetworkReply *reply = nullptr;
    if (method == QByteArrayLiteral("HEAD")) reply = nam.head(req);
    else reply = nam.get(req);
    if (s3.ignoreSslErrors)
        QObject::connect(reply, &QNetworkReply::sslErrors, reply, [reply](const QList<QSslError> &) {
            reply->ignoreSslErrors();
        });

    QEventLoop loop;
    QTimer cancelTimer;
    cancelTimer.setInterval(80);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&cancelTimer, &QTimer::timeout, &loop, [&] {
        if (cancelled(cancel)) {
            out.cancelled = true;
            reply->abort();
            loop.quit();
        }
    });
    cancelTimer.start();
    loop.exec();
    cancelTimer.stop();

    out.statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    out.serverHeader = QString::fromUtf8(reply->rawHeader("Server")).trimmed();
    out.body = reply->readAll();
    if (!out.cancelled) {
        if (out.statusCode >= 400) {
            const auto s3Err = parseS3ErrorXml(out.body);
            const QString summary = s3Err.friendlySummary();
            out.error = summary.isEmpty()
                ? QStringLiteral("HTTP %1: %2").arg(out.statusCode).arg(reply->errorString())
                : QStringLiteral("HTTP %1 (%2)").arg(out.statusCode).arg(summary);
        } else if (reply->error() != QNetworkReply::NoError && out.statusCode == 0) {
            out.error = reply->errorString();
        }
    }
    reply->deleteLater();
    return out;
}

struct ProcessRunResult {
    int exitCode = -1;
    QByteArray stdoutData;
    QByteArray stderrData;
    QString error;
    bool cancelled = false;
};

ProcessRunResult runBoundedProcess(const QString &program, const QStringList &args,
                                   const Cancellation &cancel, int timeoutMs = 8000) {
    ProcessRunResult out;
    if (cancelled(cancel)) {
        out.cancelled = true;
        return out;
    }

    QProcess proc;
    proc.start(program, args, QIODevice::ReadOnly);
    if (!proc.waitForStarted(2500)) {
        out.error = proc.error() == QProcess::FailedToStart
            ? quesail::trText(QStringLiteral("未找到系统命令 %1，请确认已安装并在 PATH 中")).arg(program)
            : quesail::trText(QStringLiteral("启动 %1 失败：%2")).arg(program, proc.errorString());
        return out;
    }

    QElapsedTimer elapsed;
    elapsed.start();
    while (proc.state() != QProcess::NotRunning) {
        if (cancelled(cancel)) {
            out.cancelled = true;
            proc.kill();
            proc.waitForFinished(1000);
            return out;
        }
        if (elapsed.elapsed() >= timeoutMs) {
            proc.kill();
            proc.waitForFinished(1000);
            out.error = quesail::trText(QStringLiteral("%1 执行超时（%2 秒）")).arg(program).arg(timeoutMs / 1000);
            return out;
        }
        proc.waitForFinished(80);
    }

    out.exitCode = proc.exitCode();
    out.stdoutData = proc.readAllStandardOutput();
    out.stderrData = proc.readAllStandardError();
    if (out.exitCode != 0) {
        const QString errText = QString::fromUtf8(out.stderrData).trimmed();
        out.error = errText.isEmpty()
            ? quesail::trText(QStringLiteral("%1 返回错误退出码 %2")).arg(program).arg(out.exitCode)
            : errText;
    }
    return out;
}

QStringList baseKubectlArgs(const ConnectionProfile &profile) {
    QStringList args;
    const QString cfg = profile.kubernetes.kubeconfigPath.trimmed();
    if (!cfg.isEmpty()) args << QStringLiteral("--kubeconfig") << cfg;
    const QString ctx = profile.kubernetes.context.trimmed();
    if (!ctx.isEmpty()) args << QStringLiteral("--context") << ctx;
    const QString host = profile.host.trimmed();
    if (!host.isEmpty()) {
        QString serverUrl = host;
        if (!serverUrl.contains(QStringLiteral("://"))) {
            serverUrl = QStringLiteral("%1://%2:%3")
                .arg(profile.tls ? QStringLiteral("https") : QStringLiteral("http"),
                     host)
                .arg(profile.port > 0 ? profile.port : 6443);
        }
        args << QStringLiteral("--server") << serverUrl;
    }
    if (profile.kubernetes.insecureSkipTlsVerify) {
        args << QStringLiteral("--insecure-skip-tls-verify=true");
    }
    if (!profile.password.isEmpty()) {
        // Passed only in memory to QProcess args and stripped from error logs below.
        args << QStringLiteral("--token=%1").arg(profile.password);
    }
    return args;
}

QString sanitizeKubectlError(QString text, const QString &token) {
    if (!token.isEmpty()) text.replace(token, QStringLiteral("******"));
    return text;
}

QString ldapScheme(const ConnectionProfile &profile) {
    return profile.tls ? QStringLiteral("ldaps") : QStringLiteral("ldap");
}

ProcessRunResult runLdapSearch(const ConnectionProfile &profile, const QString &baseDn,
                               const QString &scope, const QString &filter,
                               int sizeLimit, const Cancellation &cancel) {
    LdapConnectionSpec spec;
    spec.url = QStringLiteral("%1://%2:%3")
        .arg(ldapScheme(profile), profile.host.trimmed())
        .arg(profile.port > 0 ? profile.port : (profile.tls ? 636 : 389));
    spec.baseDn = baseDn;
    spec.bindDn = profile.user.trimmed();
    spec.startTls = !profile.tls && profile.ldap.startTls;

    QStringList args = buildLdapSearchArgs(spec, filter, sizeLimit);
    args << QStringLiteral("-s") << scope
         << QStringLiteral("-o") << QStringLiteral("nettimeout=5");

    std::unique_ptr<QTemporaryFile> pwFile;
    if (!spec.bindDn.isEmpty() && !profile.password.isEmpty()) {
        pwFile = std::make_unique<QTemporaryFile>();
        pwFile->setAutoRemove(true);
        if (!pwFile->open()) {
            ProcessRunResult err;
            err.error = QStringLiteral("无法创建临时密码文件");
            return err;
        }
        pwFile->setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        pwFile->write(profile.password.toUtf8());
        pwFile->flush();
        pwFile->close();
        args << QStringLiteral("-y") << pwFile->fileName();
    }

    return runBoundedProcess(QStringLiteral("ldapsearch"), args, cancel, 8000);
}

QueryOutcome testTcpEndpoint(const QString &host, int port, bool serverBindMode,
                             bool readBanner, const Cancellation &cancel,
                             const QString &label) {
    QueryOutcome outcome;
    if (serverBindMode) {
        QTcpServer server;
        QHostAddress bindAddr = QHostAddress::AnyIPv4;
        const QString h = host.trimmed();
        if (!h.isEmpty() && !bindAddr.setAddress(h)) {
            outcome.result.error = quesail::trText(QStringLiteral("无效监听地址：%1")).arg(h);
            return outcome;
        }
        if (!server.listen(bindAddr, quint16(port))) {
            outcome.result.error = quesail::trText(QStringLiteral("无法绑定端口 %1:%2：%3"))
                .arg(h.isEmpty() ? QStringLiteral("0.0.0.0") : h)
                .arg(port)
                .arg(server.errorString());
            return outcome;
        }
        outcome.serverVersion = quesail::trText(QStringLiteral("%1 · 本地监听端口 %2:%3 可用"))
            .arg(label, server.serverAddress().toString())
            .arg(server.serverPort());
        server.close();
        return outcome;
    }

    QTcpSocket sock;
    sock.connectToHost(host.trimmed(), quint16(port));
    QElapsedTimer elapsed;
    elapsed.start();
    while (sock.state() == QAbstractSocket::HostLookupState ||
           sock.state() == QAbstractSocket::ConnectingState) {
        if (cancelled(cancel)) {
            sock.abort();
            outcome.result.cancelled = true;
            return outcome;
        }
        if (elapsed.elapsed() >= 5000) break;
        sock.waitForConnected(80);
    }
    if (sock.state() != QAbstractSocket::ConnectedState) {
        outcome.result.error = sock.errorString().isEmpty()
            ? quesail::trText(QStringLiteral("连接 %1:%2 超时")).arg(host).arg(port)
            : sock.errorString();
        return outcome;
    }
    QString bannerNote;
    if (readBanner && sock.waitForReadyRead(300)) {
        const QByteArray raw = sock.read(512);
        QByteArray iac;
        const QString trimmed = QString::fromUtf8(processTelnetStream(raw, iac)).simplified();
        if (!trimmed.isEmpty()) bannerNote = QStringLiteral(" · ") + trimmed.left(48);
    }
    sock.disconnectFromHost();
    outcome.serverVersion = QStringLiteral("%1 · %2:%3%4").arg(label, host.trimmed()).arg(port).arg(bannerNote);
    return outcome;
}

} // namespace

QueryOutcome testInfraConnection(const ConnectionProfile &profile, const Cancellation &cancel) {
    QueryOutcome outcome;
    try {
        validateConnectionOptions(profile);
    } catch (const std::exception &e) {
        outcome.result.error = QString::fromUtf8(e.what());
        return outcome;
    }

    if (isObjectStorage(profile.driver)) {
        const auto s3 = objectStorageProfileFromConnection(profile);
        if (profile.driver == DatabaseKind::Ftp) {
            QString banner, err;
            if (!testFtpConnection(s3, &banner, &err)) outcome.result.error = err;
            else outcome.serverVersion = QStringLiteral("FTP · %1").arg(banner.section(QLatin1Char('\n'), 0, 0));
            return outcome;
        }
        if (profile.driver == DatabaseKind::Smb) {
            QString serverInfo, err;
            if (!testSmbConnection(smbConnectionSpecFromProfile(profile), &serverInfo, &err)) outcome.result.error = err;
            else outcome.serverVersion = serverInfo.isEmpty() ? QStringLiteral("SMB2/SMB3") : serverInfo;
            return outcome;
        }
        if (profile.driver == DatabaseKind::Sftp) {
            QString serverInfo, err;
            if (!testSftpStorageConnection(sftpStorageSpecFromProfile(profile), &serverInfo, &err)) outcome.result.error = err;
            else outcome.serverVersion = serverInfo.isEmpty() ? QStringLiteral("SFTP") : serverInfo;
            return outcome;
        }
        if (profile.driver == DatabaseKind::AzureBlob) {
            const auto signedReq = signAzureBlobRequest(s3, "GET", {}, {}, QMap<QString, QString>{{QStringLiteral("comp"), QStringLiteral("list")}});
            QNetworkAccessManager nam;
            QNetworkRequest req(signedReq.url);
            req.setTransferTimeout(8000);
            for (auto it = signedReq.headers.cbegin(); it != signedReq.headers.cend(); ++it) req.setRawHeader(it.key(), it.value());
            QNetworkReply *reply = nam.get(req);
            QEventLoop loop;
            QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
            loop.exec();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (status >= 400 || (reply->error() != QNetworkReply::NoError && status == 0))
                outcome.result.error = status > 0 ? QStringLiteral("HTTP %1: %2").arg(status).arg(reply->errorString()) : reply->errorString();
            else
                outcome.serverVersion = QStringLiteral("Azure Blob · HTTP %1").arg(status);
            reply->deleteLater();
            return outcome;
        }
        if (profile.driver == DatabaseKind::WebHdfs) {
            const QUrl url = buildWebHdfsUrl(s3, profile.objectStorage.bucket.isEmpty() ? QStringLiteral("/") : profile.objectStorage.bucket, QStringLiteral("LISTSTATUS"));
            QNetworkAccessManager nam;
            QNetworkRequest req(url);
            req.setTransferTimeout(8000);
            if (!s3.secretAccessKey.isEmpty()) req.setRawHeader("Authorization", "Bearer " + s3.secretAccessKey.toUtf8());
            QNetworkReply *reply = nam.get(req);
            QEventLoop loop;
            QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
            loop.exec();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (status >= 400 || (reply->error() != QNetworkReply::NoError && status == 0))
                outcome.result.error = status > 0 ? QStringLiteral("HTTP %1: %2").arg(status).arg(reply->errorString()) : reply->errorString();
            else
                outcome.serverVersion = QStringLiteral("WebHDFS · HTTP %1").arg(status);
            reply->deleteLater();
            return outcome;
        }
        if (profile.driver == DatabaseKind::WebDav) {
            QNetworkAccessManager nam;
            const QUrl url = buildWebDavUrl(s3, profile.objectStorage.bucket.trimmed());
            QNetworkRequest req(url);
            req.setTransferTimeout(10000);
            req.setRawHeader("Depth", "0");
            req.setRawHeader("Content-Type", "application/xml; charset=utf-8");
            const QByteArray auth = webDavAuthHeader(s3);
            if (!auth.isEmpty()) req.setRawHeader("Authorization", auth);
            const QByteArray body = QByteArrayLiteral("<?xml version=\"1.0\" encoding=\"utf-8\"?><d:propfind xmlns:d=\"DAV:\"><d:prop><d:resourcetype/></d:prop></d:propfind>");
            QBuffer buf;
            buf.setData(body);
            buf.open(QIODevice::ReadOnly);
            QNetworkReply *reply = nam.sendCustomRequest(req, QByteArrayLiteral("PROPFIND"), &buf);
            if (s3.ignoreSslErrors)
                QObject::connect(reply, &QNetworkReply::sslErrors, reply, [reply](const QList<QSslError> &) { reply->ignoreSslErrors(); });
            QEventLoop loop;
            QTimer cancelTimer;
            cancelTimer.setInterval(80);
            QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
            QObject::connect(&cancelTimer, &QTimer::timeout, &loop, [&] {
                if (cancelled(cancel)) { outcome.result.cancelled = true; reply->abort(); loop.quit(); }
            });
            cancelTimer.start();
            loop.exec();
            cancelTimer.stop();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const QString serverHeader = QString::fromUtf8(reply->rawHeader("Server")).trimmed();
            if (!outcome.result.cancelled) {
                if (status >= 400 || (reply->error() != QNetworkReply::NoError && status == 0))
                    outcome.result.error = status > 0
                        ? QStringLiteral("HTTP %1: %2").arg(status).arg(reply->errorString())
                        : reply->errorString();
                else
                    outcome.serverVersion = QStringLiteral("WebDAV · HTTP %1%2")
                        .arg(status)
                        .arg(serverHeader.isEmpty() ? QString{} : QStringLiteral(" (%1)").arg(serverHeader));
            }
            reply->deleteLater();
            return outcome;
        }
        const QString bucket = profile.objectStorage.bucket.trimmed();
        QMap<QString, QString> params;
        if (!bucket.isEmpty()) {
            params.insert(QStringLiteral("list-type"), QStringLiteral("2"));
            params.insert(QStringLiteral("max-keys"), QStringLiteral("1"));
        }
        const auto res = runSignedS3Request(s3, QByteArrayLiteral("GET"), bucket, {}, params, cancel);
        if (res.cancelled) {
            outcome.result.cancelled = true;
            return outcome;
        }
        if (!res.error.isEmpty()) {
            outcome.result.error = res.error;
            return outcome;
        }
        const int buckets = bucket.isEmpty() ? parseS3BucketsXml(res.body).size() : 1;
        outcome.serverVersion = QStringLiteral("%1 · HTTP %2%3%4")
            .arg(databaseKindName(profile.driver))
            .arg(res.statusCode)
            .arg(res.serverHeader.isEmpty() ? QString{} : QStringLiteral(" (%1)").arg(res.serverHeader))
            .arg(bucket.isEmpty() ? quesail::trText(QStringLiteral(" · %1 个存储桶")).arg(buckets)
                                  : quesail::trText(QStringLiteral(" · 存储桶 %1")).arg(bucket));
        return outcome;
    }

    if (profile.driver == DatabaseKind::Docker) {
        const auto ep = parseDockerEndpoint(profile.host, profile.port, profile.tls);
        QString ver, err;
        if (!pingDockerEngine(ep, &ver, &err)) outcome.result.error = err;
        else outcome.serverVersion = ver;
        return outcome;
    }
    if (profile.driver == DatabaseKind::HttpApi) {
        ApiHttpRequest req;
        req.method = QStringLiteral("HEAD");
        req.url = QStringLiteral("%1://%2:%3/").arg(profile.tls ? QStringLiteral("https") : QStringLiteral("http"),
                                                    profile.host.trimmed()).arg(profile.port > 0 ? profile.port : (profile.tls ? 443 : 80));
        req.timeoutMs = 5000;
        const auto resp = executeApiHttpRequest(req);
        if (!resp.error.isEmpty()) outcome.result.error = resp.error;
        else outcome.serverVersion = QStringLiteral("HTTP %1 · %2 ms").arg(resp.statusCode).arg(resp.elapsedMs);
        return outcome;
    }
    if (profile.driver == DatabaseKind::WebSocket) {
        const QString url = QStringLiteral("%1://%2:%3/").arg(profile.tls ? QStringLiteral("wss") : QStringLiteral("ws"),
                                                              profile.host.trimmed()).arg(profile.port > 0 ? profile.port : (profile.tls ? 443 : 80));
        QString st, err;
        if (!probeWebSocketEndpoint(url, &st, &err)) outcome.result.error = err;
        else outcome.serverVersion = st;
        return outcome;
    }
    if (profile.driver == DatabaseKind::Grpc) {
        QString err;
        const auto svcs = listGrpcServices(QStringLiteral("%1:%2").arg(profile.host.trimmed()).arg(profile.port > 0 ? profile.port : 50051),
                                           !profile.tls, {}, &err);
        if (!err.isEmpty()) outcome.result.error = err;
        else outcome.serverVersion = quesail::trText(QStringLiteral("gRPC (%1 个服务)")).arg(int(svcs.size()));
        return outcome;
    }
    if (profile.driver == DatabaseKind::Rdp) {
        QString info, err;
        if (!probeRdpServer(profile.host, profile.port > 0 ? profile.port : 3389, &info, &err)) outcome.result.error = err;
        else outcome.serverVersion = info;
        return outcome;
    }
    if (profile.driver == DatabaseKind::Vnc) {
        QString banner, err;
        if (!probeVncServer(profile.host, profile.port > 0 ? profile.port : 5900, &banner, &err)) outcome.result.error = err;
        else outcome.serverVersion = banner;
        return outcome;
    }
    if (profile.driver == DatabaseKind::Telnet) {
        return testTcpEndpoint(profile.host, profile.port > 0 ? profile.port : 23,
                               false, true, cancel, QStringLiteral("Telnet"));
    }

    if (profile.driver == DatabaseKind::TcpSocket) {
        const bool serverMode = profile.comm.mode.compare(QLatin1String("server"), Qt::CaseInsensitive) == 0;
        return testTcpEndpoint(profile.host, profile.port > 0 ? profile.port : 8080,
                               serverMode, false, cancel,
                               serverMode ? QStringLiteral("TCP Server") : QStringLiteral("TCP Client"));
    }

    if (profile.driver == DatabaseKind::SerialPort) {
        SerialPortConfig cfg;
        cfg.devicePath = profile.host.trimmed();
        cfg.baudRate = profile.comm.baudRate;
        cfg.dataBits = profile.comm.dataBits;
        cfg.stopBits = profile.comm.stopBits;
        cfg.parity = profile.comm.parity.isEmpty() ? 'N' : profile.comm.parity.at(0).toLatin1();
        SerialPortHandle handle;
        QString err;
        if (!handle.open(cfg, &err)) {
            outcome.result.error = err.isEmpty() ? quesail::trText(QStringLiteral("无法打开串口设备 %1")).arg(cfg.devicePath) : err;
            return outcome;
        }
        handle.close();
        outcome.serverVersion = quesail::trText(QStringLiteral("串口 %1 · %2 %3%4%5"))
            .arg(cfg.devicePath)
            .arg(cfg.baudRate)
            .arg(cfg.dataBits)
            .arg(QChar(cfg.parity))
            .arg(cfg.stopBits);
        return outcome;
    }

    if (profile.driver == DatabaseKind::Kubernetes) {
        QStringList args = baseKubectlArgs(profile);
        args << QStringLiteral("version") << QStringLiteral("--output=json")
             << QStringLiteral("--request-timeout=5s");
        const auto res = runBoundedProcess(QStringLiteral("kubectl"), args, cancel, 8000);
        if (res.cancelled) {
            outcome.result.cancelled = true;
            return outcome;
        }
        if (!res.error.isEmpty()) {
            outcome.result.error = sanitizeKubectlError(res.error, profile.password);
            return outcome;
        }
        QString versionText = QStringLiteral("Kubernetes");
        const QJsonDocument doc = QJsonDocument::fromJson(res.stdoutData);
        if (doc.isObject()) {
            const auto sv = doc.object().value(QStringLiteral("serverVersion")).toObject();
            const QString gitVer = sv.value(QStringLiteral("gitVersion")).toString();
            const QString platform = sv.value(QStringLiteral("platform")).toString();
            if (!gitVer.isEmpty()) {
                versionText = platform.isEmpty()
                    ? QStringLiteral("Kubernetes %1").arg(gitVer)
                    : QStringLiteral("Kubernetes %1 (%2)").arg(gitVer, platform);
            }
        }
        outcome.serverVersion = versionText;
        return outcome;
    }

    if (profile.driver == DatabaseKind::Ldap) {
        const auto res = runLdapSearch(profile, profile.ldap.baseDn.trimmed(),
                                       QStringLiteral("base"),
                                       QStringLiteral("(objectClass=*)"), 1, cancel);
        if (res.cancelled) {
            outcome.result.cancelled = true;
            return outcome;
        }
        if (!res.error.isEmpty()) {
            outcome.result.error = res.error;
            return outcome;
        }
        outcome.serverVersion = QStringLiteral("%1 · %2:%3%4")
            .arg(profile.tls ? QStringLiteral("LDAPS") : QStringLiteral("LDAP"))
            .arg(profile.host.trimmed())
            .arg(profile.port > 0 ? profile.port : (profile.tls ? 636 : 389))
            .arg(profile.ldap.startTls && !profile.tls ? QStringLiteral(" (StartTLS)") : QString{});
        return outcome;
    }

    if (isTracingService(profile.driver)) {
        QString info, err;
        if (!testTracingConnection(profile, &info, &err)) outcome.result.error = err;
        else outcome.serverVersion = info;
        return outcome;
    }
    if (profile.driver == DatabaseKind::SchemaRegistry) {
        QString info, err;
        if (!testSchemaRegistryConnection(profile, &info, &err)) outcome.result.error = err;
        else outcome.serverVersion = info;
        return outcome;
    }
    if (profile.driver == DatabaseKind::DockerRegistry) {
        QString info, err;
        if (!testOciRegistryConnection(profile, &info, &err)) outcome.result.error = err;
        else outcome.serverVersion = info;
        return outcome;
    }
    if (profile.driver == DatabaseKind::Nessie) {
        const auto res = testNessieConnection(profile);
        if (!res.ok) outcome.result.error = res.error;
        else outcome.serverVersion = res.message.isEmpty() ? QStringLiteral("Project Nessie") : res.message;
        return outcome;
    }
    if (isCloudTableSource(profile.driver)) {
        QString info, err;
        if (!testCloudTableConnection(profile, &info, &err)) outcome.result.error = err;
        else outcome.serverVersion = info;
        return outcome;
    }
    if (isWorkflowScheduler(profile.driver)) {
        QString info, err;
        if (!testWorkflowSchedulerConnection(profile, &info, &err)) outcome.result.error = err;
        else outcome.serverVersion = info;
        return outcome;
    }
    if (profile.driver == DatabaseKind::UnityCatalog) {
        QString info, err;
        if (!testUnityCatalogConnection(profile, &info, &err)) outcome.result.error = err;
        else outcome.serverVersion = info;
        return outcome;
    }
    if (isBaaSPlatform(profile.driver)) {
        QString info, err;
        if (!testCloudPlatformConnection(profile, &info, &err)) outcome.result.error = err;
        else outcome.serverVersion = info;
        return outcome;
    }
    if (isObsOpsService(profile.driver)) {
        QString info, err;
        if (!testObsOpsConnection(profile, &info, &err)) outcome.result.error = err;
        else outcome.serverVersion = info;
        return outcome;
    }
    if (isApiGatewayService(profile.driver)) {
        const auto res = testApiGatewayConnection(profile);
        if (!res.ok) outcome.result.error = res.error;
        else outcome.serverVersion = res.summary.isEmpty() ? res.version : res.summary;
        return outcome;
    }
    if (isDevOpsService(profile.driver)) {
        QString info, err;
        if (!testDevopsPlatformConnection(profile, &info, &err)) outcome.result.error = err;
        else outcome.serverVersion = info;
        return outcome;
    }
    if (profile.driver == DatabaseKind::Vespa) {
        QString info, err;
        if (!testVespaConnection(profile, &info, &err)) outcome.result.error = err;
        else outcome.serverVersion = info;
        return outcome;
    }
    if (profile.driver == DatabaseKind::Dgraph) {
        const auto res = testDgraphConnection(profile);
        if (!res.ok) outcome.result.error = res.error;
        else outcome.serverVersion = res.summary.isEmpty() ? res.version : res.summary;
        return outcome;
    }
    if (profile.driver == DatabaseKind::TiKvPd) {
        const auto res = testTiKvPdConnection(profile);
        if (!res.ok) outcome.result.error = res.error;
        else outcome.serverVersion = res.summary.isEmpty() ? res.version : res.summary;
        return outcome;
    }
    if (profile.driver == DatabaseKind::Emqx) {
        const auto res = testEmqxConnection(profile);
        if (!res.ok) outcome.result.error = res.error;
        else outcome.serverVersion = res.summary.isEmpty() ? res.version : res.summary;
        return outcome;
    }
    if (profile.driver == DatabaseKind::Jenkins) {
        const auto res = testJenkinsConnection(profile);
        if (!res.ok) outcome.result.error = res.error;
        else outcome.serverVersion = res.summary.isEmpty() ? res.nodeDescription : res.summary;
        return outcome;
    }

    outcome.result.error = QStringLiteral("不支持测试此基础设施连接类型");
    return outcome;
}

CatalogResult loadInfraCatalog(const ConnectionProfile &profile, const CatalogNode &node,
                               const Cancellation &cancel) {
    CatalogResult result;
    if (cancelled(cancel)) {
        result.cancelled = true;
        return result;
    }

    if (profile.driver == DatabaseKind::Ssh) {
        if (node.kind == QLatin1String("connection")) {
            auto addChild = [&](const QString &kind, const QString &name, const QString &key, const QString &detail = {}) {
                CatalogNode child;
                child.kind = kind;
                child.name = name;
                child.key = key;
                child.detail = detail;
                child.expandable = false;
                result.nodes.append(child);
            };
            addChild(QStringLiteral("ssh_terminal"), QStringLiteral("终端 (SSH)"), QStringLiteral("terminal"),
                     profile.ssh.x11Forwarding ? QStringLiteral("X11") : QString{});
            addChild(QStringLiteral("ssh_sftp"), QStringLiteral("SFTP 文件"), QStringLiteral("sftp"));
            addChild(QStringLiteral("ssh_forwards"), QStringLiteral("端口转发"), QStringLiteral("forwards"),
                     profile.ssh.portForwards.isEmpty()
                         ? QString{}
                         : quesail::trText(QStringLiteral("%1 条规则")).arg(profile.ssh.portForwards.size()));
            addChild(QStringLiteral("ssh_processes"), QStringLiteral("进程监控"), QStringLiteral("processes"));
            addChild(QStringLiteral("ssh_systemd"), QStringLiteral("Systemd 服务"), QStringLiteral("systemd"));
            addChild(QStringLiteral("ssh_nginx"), QStringLiteral("Nginx 配置"), QStringLiteral("nginx"));
            addChild(QStringLiteral("ssh_docker"), QStringLiteral("Docker 容器"), QStringLiteral("docker"));
            addChild(QStringLiteral("ssh_frp"), QStringLiteral("FRP 内网穿透"), QStringLiteral("frp"));
            addChild(QStringLiteral("ssh_dns"), QStringLiteral("DNS 配置"), QStringLiteral("dns"));
            addChild(QStringLiteral("ssh_firewall"), QStringLiteral("防火墙管理"), QStringLiteral("firewall"));
            addChild(QStringLiteral("ssh_python"), QStringLiteral("Python 环境"), QStringLiteral("python"));
            addChild(QStringLiteral("ssh_updates"), QStringLiteral("系统更新"), QStringLiteral("updates"));
            addChild(QStringLiteral("ssh_file_search"), QStringLiteral("文件搜索"), QStringLiteral("file_search"));
        }
        return result;
    }

    if (isObjectStorage(profile.driver)) {
        if (node.kind == QLatin1String("connection")) {
            const auto s3 = objectStorageProfileFromConnection(profile);
            if (profile.driver == DatabaseKind::WebDav) {
                QNetworkAccessManager nam;
                const QUrl url = buildWebDavUrl(s3, profile.objectStorage.bucket.trimmed());
                QNetworkRequest req(url);
                req.setTransferTimeout(10000);
                req.setRawHeader("Depth", "1");
                req.setRawHeader("Content-Type", "application/xml; charset=utf-8");
                const QByteArray auth = webDavAuthHeader(s3);
                if (!auth.isEmpty()) req.setRawHeader("Authorization", auth);
                const QByteArray body = QByteArrayLiteral("<?xml version=\"1.0\" encoding=\"utf-8\"?><d:propfind xmlns:d=\"DAV:\"><d:allprop/></d:propfind>");
                QBuffer buf;
                buf.setData(body);
                buf.open(QIODevice::ReadOnly);
                QNetworkReply *reply = nam.sendCustomRequest(req, QByteArrayLiteral("PROPFIND"), &buf);
                if (s3.ignoreSslErrors)
                    QObject::connect(reply, &QNetworkReply::sslErrors, reply, [reply](const QList<QSslError> &) { reply->ignoreSslErrors(); });
                QEventLoop loop;
                QTimer cancelTimer;
                cancelTimer.setInterval(80);
                QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
                QObject::connect(&cancelTimer, &QTimer::timeout, &loop, [&] {
                    if (cancelled(cancel)) { result.cancelled = true; reply->abort(); loop.quit(); }
                });
                cancelTimer.start();
                loop.exec();
                cancelTimer.stop();
                const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                const QByteArray respBody = reply->readAll();
                if (!result.cancelled) {
                    if (status >= 400 || (reply->error() != QNetworkReply::NoError && status == 0)) {
                        result.error = status > 0
                            ? QStringLiteral("HTTP %1: %2").arg(status).arg(reply->errorString())
                            : reply->errorString();
                    } else {
                        const auto items = parseWebDavPropfindXml(respBody, url.path());
                        for (const auto &it : items) {
                            if (!it.folder) continue;
                            CatalogNode child;
                            child.kind = QStringLiteral("storage_bucket");
                            child.name = it.displayName;
                            child.database = it.key;
                            child.detail = it.lastModified.left(10);
                            child.expandable = false;
                            result.nodes.append(child);
                        }
                        if (result.nodes.isEmpty()) {
                            CatalogNode rootDir;
                            rootDir.kind = QStringLiteral("storage_bucket");
                            rootDir.name = QStringLiteral("/");
                            rootDir.database = QStringLiteral("/");
                            rootDir.expandable = false;
                            result.nodes.append(rootDir);
                        }
                    }
                }
                reply->deleteLater();
                return result;
            }
            const auto res = runSignedS3Request(s3, QByteArrayLiteral("GET"), {}, {}, {}, cancel);
            if (res.cancelled) {
                result.cancelled = true;
                return result;
            }
            const QString configuredBucket = profile.objectStorage.bucket.trimmed();
            if (res.error.isEmpty()) {
                const auto buckets = parseS3BucketsXml(res.body);
                for (const auto &b : buckets) {
                    CatalogNode child;
                    child.kind = QStringLiteral("storage_bucket");
                    child.name = b.name;
                    child.database = b.name;
                    child.detail = b.createdAt.left(10);
                    child.expandable = false;
                    result.nodes.append(child);
                }
                if (result.nodes.isEmpty() && !configuredBucket.isEmpty()) {
                    CatalogNode child;
                    child.kind = QStringLiteral("storage_bucket");
                    child.name = configuredBucket;
                    child.database = configuredBucket;
                    child.expandable = false;
                    result.nodes.append(child);
                }
            } else if (!configuredBucket.isEmpty()) {
                CatalogNode child;
                child.kind = QStringLiteral("storage_bucket");
                child.name = configuredBucket;
                child.database = configuredBucket;
                child.detail = quesail::trText(QStringLiteral("默认桶"));
                child.expandable = false;
                result.nodes.append(child);
            } else {
                result.error = res.error;
            }
        }
        return result;
    }

    if (profile.driver == DatabaseKind::Kubernetes) {
        if (node.kind == QLatin1String("connection")) {
            QStringList args = baseKubectlArgs(profile);
            args << QStringLiteral("get") << QStringLiteral("namespaces")
                 << QStringLiteral("-o") << QStringLiteral("json")
                 << QStringLiteral("--request-timeout=5s");
            const auto res = runBoundedProcess(QStringLiteral("kubectl"), args, cancel, 8000);
            if (res.cancelled) {
                result.cancelled = true;
                return result;
            }
            if (!res.error.isEmpty()) {
                const QString defNs = profile.kubernetes.defaultNamespace.trimmed();
                if (!defNs.isEmpty()) {
                    CatalogNode child;
                    child.kind = QStringLiteral("k8s_namespace");
                    child.name = defNs;
                    child.database = defNs;
                    child.detail = QStringLiteral("默认");
                    child.expandable = true;
                    result.nodes.append(child);
                    return result;
                }
                result.error = sanitizeKubectlError(res.error, profile.password);
                return result;
            }
            const auto items = parseKubectlResourceListJson(res.stdoutData, QStringLiteral("Namespace"));
            for (const auto &item : items) {
                CatalogNode child;
                child.kind = QStringLiteral("k8s_namespace");
                child.name = item.name;
                child.database = item.name;
                child.detail = item.status;
                child.expandable = true;
                result.nodes.append(child);
            }
        } else if (node.kind == QLatin1String("k8s_namespace")) {
            const QStringList kinds = {
                QStringLiteral("Pods"),
                QStringLiteral("Deployments"),
                QStringLiteral("Services"),
                QStringLiteral("ConfigMaps"),
                QStringLiteral("Secrets"),
                QStringLiteral("Ingresses"),
                QStringLiteral("Nodes")
            };
            for (const auto &k : kinds) {
                CatalogNode child;
                child.kind = QStringLiteral("k8s_resource_kind");
                child.name = k;
                child.database = node.database.isEmpty() ? node.name : node.database;
                child.expandable = false;
                result.nodes.append(child);
            }
        }
        return result;
    }

    if (profile.driver == DatabaseKind::Ldap) {
        if (node.kind == QLatin1String("connection")) {
            const QString baseDn = profile.ldap.baseDn.trimmed();
            const QString filter = profile.ldap.defaultFilter.trimmed().isEmpty()
                ? QStringLiteral("(objectClass=*)")
                : profile.ldap.defaultFilter.trimmed();
            const auto res = runLdapSearch(profile, baseDn, QStringLiteral("one"), filter, 200, cancel);
            if (res.cancelled) {
                result.cancelled = true;
                return result;
            }
            if (!res.error.isEmpty()) {
                result.error = res.error;
                return result;
            }
            const auto entries = parseLdifEntries(QString::fromUtf8(res.stdoutData), profile.ldap.maskSecrets);
            for (const auto &entry : entries) {
                CatalogNode child;
                child.kind = QStringLiteral("ldap_entry");
                const qsizetype comma = entry.dn.indexOf(',');
                child.name = comma > 0 ? entry.dn.left(comma) : entry.dn;
                child.key = entry.dn;
                child.database = baseDn;
                child.detail = quesail::trText(QStringLiteral("%1 属性")).arg(entry.attributes.size());
                child.expandable = false;
                result.nodes.append(child);
            }
        }
        return result;
    }

    return result;
}

} // namespace quesail
