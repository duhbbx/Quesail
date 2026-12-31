// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "connection_transport_tester.hpp"

#include "components.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QMessageBox>
#include <QMetaObject>
#include <QWidget>

#include <exception>
#include <utility>

namespace quesail::ui {

ConnectionTransportTester::ConnectionTransportTester(QObject *parent)
    : QObject(parent) {}

ConnectionTransportTester::~ConnectionTransportTester() {
    cancel();
}

void ConnectionTransportTester::cancel() {
    if (cancel_)
        cancel_->store(true);
}

void ConnectionTransportTester::runTest(
    TransportTestKind kind,
    const ConnectionProfile &profile,
    std::function<void(const TransportTestResult &)> onFinished) {
    startTask(kind, profile, std::move(onFinished));
}

void ConnectionTransportTester::runSshTest(
    const ConnectionProfile &profile,
    std::function<void(const TransportTestResult &)> onFinished) {
    startTask(TransportTestKind::Ssh, profile, std::move(onFinished));
}

void ConnectionTransportTester::runSslTest(
    const ConnectionProfile &profile,
    std::function<void(const TransportTestResult &)> onFinished) {
    startTask(TransportTestKind::Ssl, profile, std::move(onFinished));
}

void ConnectionTransportTester::startTask(
    TransportTestKind kind,
    const ConnectionProfile &profile,
    std::function<void(const TransportTestResult &)> onFinished) {
    if (busy_)
        return;
    cancel_ = cancellation();
    const Cancellation token = cancel_;
    QPointer<ConnectionTransportTester> self(this);
    busy_ = true;

    QThread *thread = QThread::create([self, kind, profile, token, onFinished = std::move(onFinished)]() mutable {
        TransportTestResult res;
        try {
            if (kind == TransportTestKind::Ssh) res = testSshTransport(profile, token, true);
            else if (kind == TransportTestKind::Ssl) res = testSslTransport(profile, token);
            else if (kind == TransportTestKind::HttpTunnel) res = testHttpTunnelTransport(profile, token);
            else if (kind == TransportTestKind::HttpTunnelProxy) res = testHttpTunnelProxyTransport(profile, token);
            else if (kind == TransportTestKind::NetworkProxy) res = testNetworkProxyTransport(profile, token);
        } catch (const std::exception &e) {
            res.ok = false;
            res.cancelled = token && token->load();
            res.error = QString::fromUtf8(e.what());
        } catch (...) {
            res.ok = false;
            res.cancelled = token && token->load();
            res.error = trText(QStringLiteral("传输层测试发生未知异常"));
        }
        if (self.isNull())
            return;
        QMetaObject::invokeMethod(self.data(), [self, res, onFinished = std::move(onFinished)]() mutable {
            if (self.isNull())
                return;
            self->busy_ = false;
            if (onFinished)
                onFinished(res);
        }, Qt::QueuedConnection);
    });
    thread_ = thread;
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

bool ConnectionTransportTester::confirmAndApplySshHostKey(
    QWidget *parent,
    const ConnectionProfile &tested,
    const TransportTestResult &result,
    QString &directHostKeyOut,
    const std::function<bool(const QString &, const QString &)> &trustSshHop) {
    if (result.sshHostKey.isEmpty())
        return false;
    const int hop = result.sshHostKeyHop;
    const bool validHop = hop >= 0 && hop < int(tested.sshJumps.size());
    const QString host = validHop ? tested.sshJumps.at(hop).host : tested.ssh.host;
    const int port = validHop ? tested.sshJumps.at(hop).port : tested.ssh.port;
    const QString warning = trText(result.sshHostKeyMismatch
        ? QStringLiteral("SSH 服务器：%1:%2\n指纹：%3\n\n请通过可信渠道核对指纹。已保存的密钥发生变化。是否替换并重新测试？")
        : QStringLiteral("SSH 服务器：%1:%2\n指纹：%3\n\n请通过可信渠道核对指纹。是否信任此密钥并重新测试？"))
        .arg(host).arg(port).arg(result.sshFingerprint);
    if (MessageDialog::warning(parent, trText(QStringLiteral("核对 SSH 主机密钥")), warning,
                               QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) {
        return false;
    }
    if (hop < 0) {
        directHostKeyOut = result.sshHostKey;
        return true;
    }
    const QString hopId = (validHop && !tested.sshJumps.at(hop).hopProfileId.isEmpty())
        ? tested.sshJumps.at(hop).hopProfileId
        : tested.ssh.jumpIds.value(hop);
    return trustSshHop && trustSshHop(hopId, result.sshHostKey);
}

void ConnectionTransportTester::executeForDialog(
    QWidget *dialogParent,
    TransportTestKind kind,
    const ConnectionProfile &candidate,
    QString &directHostKeyOut,
    const std::function<bool(const QString &, const QString &)> &trustSshHop,
    const std::function<void(bool)> &setBusy,
    const std::function<void(const QString &, const QString &, const QString &)> &showResult,
    std::function<void()> retryCallback) {
    if (busy_)
        return;
    static constexpr struct { TransportTestKind kind; const char *busyKey; } kBusyTable[] = {
        {TransportTestKind::Ssh, "正在测试 SSH 连接"},
        {TransportTestKind::Ssl, "正在测试 SSL 连接"},
        {TransportTestKind::HttpTunnel, "正在测试 HTTP 隧道"},
        {TransportTestKind::HttpTunnelProxy, "正在测试 HTTP 代理"},
        {TransportTestKind::NetworkProxy, "正在测试网络代理"},
    };
    QString busyKey = QStringLiteral("正在测试 SSH 连接");
    for (int i = 0; i < int(sizeof(kBusyTable) / sizeof(kBusyTable[0])); ++i) {
        if (kBusyTable[i].kind == kind) {
            busyKey = QString::fromUtf8(kBusyTable[i].busyKey);
            break;
        }
    }
    const QString busyText = trText(busyKey);
    if (setBusy) setBusy(true);
    if (showResult) showResult(busyText, {}, {});
    QPointer<ConnectionTransportTester> self(this);
    QPointer<QWidget> parentGuard(dialogParent);
    auto handler = [self, parentGuard, candidate, &directHostKeyOut, trustSshHop,
                    setBusy, showResult, retryCallback = std::move(retryCallback)](
                       const TransportTestResult &res) mutable {
        if (self.isNull())
            return;
        if (setBusy) setBusy(false);
        if (res.cancelled) {
            if (showResult) showResult(trText(QStringLiteral("测试已停止")), {}, {});
            return;
        }
        if (!res.sshHostKey.isEmpty() && !parentGuard.isNull() &&
            confirmAndApplySshHostKey(parentGuard.data(), candidate, res, directHostKeyOut, trustSshHop)) {
            if (retryCallback) retryCallback();
            return;
        }
        const auto &colors = activeThemeSpec().colors;
        const QString msg = res.ok ? res.summary
                                   : trText(QStringLiteral("测试失败：%1")).arg(res.error);
        const QString hex = res.ok ? colors.success : colors.danger;
        if (showResult) showResult(msg, hex, res.detail);
    };
    runTest(kind, candidate, std::move(handler));
}

} // namespace quesail::ui
