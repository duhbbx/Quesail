// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/transport_test.hpp"

#include <QObject>
#include <QPointer>
#include <QThread>

#include <functional>

class QWidget;

namespace quesail::ui {

class ConnectionTransportTester final : public QObject {
public:
    explicit ConnectionTransportTester(QObject *parent = nullptr);
    ~ConnectionTransportTester() override;

    bool busy() const { return busy_; }
    void cancel();

    void runTest(TransportTestKind kind,
                 const ConnectionProfile &profile,
                 std::function<void(const TransportTestResult &)> onFinished);
    void runSshTest(const ConnectionProfile &profile,
                    std::function<void(const TransportTestResult &)> onFinished);
    void runSslTest(const ConnectionProfile &profile,
                    std::function<void(const TransportTestResult &)> onFinished);

    void executeForDialog(QWidget *dialogParent,
                          TransportTestKind kind,
                          const ConnectionProfile &candidate,
                          QString &directHostKeyOut,
                          const std::function<bool(const QString &, const QString &)> &trustSshHop,
                          const std::function<void(bool)> &setBusy,
                          const std::function<void(const QString &, const QString &, const QString &)> &showResult,
                          std::function<void()> retryCallback);

    static bool confirmAndApplySshHostKey(
        QWidget *parent,
        const ConnectionProfile &tested,
        const TransportTestResult &result,
        QString &directHostKeyOut,
        const std::function<bool(const QString &, const QString &)> &trustSshHop);

private:
    void startTask(TransportTestKind kind,
                   const ConnectionProfile &profile,
                   std::function<void(const TransportTestResult &)> onFinished);

    Cancellation cancel_;
    QPointer<QThread> thread_;
    bool busy_ = false;
};

} // namespace quesail::ui
