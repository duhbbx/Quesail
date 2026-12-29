// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "api_client_pane.hpp"
#include "components.hpp"
#include "../src/core/api_client_tools.hpp"
#include "quesail/i18n.hpp"

#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSplitter>
#include <QThreadPool>
#include <QVBoxLayout>

namespace quesail::ui {

ApiClientPane::ApiClientPane(const quesail::ConnectionProfile &profile, QWidget *parent)
    : QWidget(parent), profile_(profile) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(8);

    auto *bar = new QHBoxLayout;
    methodCombo_ = new Select;
    if (profile.driver == quesail::DatabaseKind::WebSocket) {
        methodCombo_->addItems(QStringList{QStringLiteral("WS PROBE")});
    } else if (profile.driver == quesail::DatabaseKind::Grpc) {
        methodCombo_->addItems(QStringList{QStringLiteral("gRPC LIST"), QStringLiteral("gRPC CALL")});
    } else {
        methodCombo_->addItems(QStringList{
            QStringLiteral("GET"), QStringLiteral("POST"), QStringLiteral("PUT"),
            QStringLiteral("PATCH"), QStringLiteral("DELETE"), QStringLiteral("HEAD")
        });
    }
    urlEdit_ = new TextInput;
    const QString scheme = profile.driver == quesail::DatabaseKind::WebSocket
        ? (profile.tls ? QStringLiteral("wss") : QStringLiteral("ws"))
        : (profile.tls ? QStringLiteral("https") : QStringLiteral("http"));
    const QString defaultUrl = profile.driver == quesail::DatabaseKind::Grpc
        ? QStringLiteral("%1:%2").arg(profile.host).arg(profile.port > 0 ? profile.port : 50051)
        : QStringLiteral("%1://%2:%3/").arg(scheme, profile.host).arg(profile.port > 0 ? profile.port : (profile.tls ? 443 : 80));
    urlEdit_->setText(defaultUrl);

    auto *sendBtn = new PushButton(quesail::trText(QStringLiteral("发送")));
    statusLabel_ = new QLabel(quesail::trText(QStringLiteral("就绪")));
    statusLabel_->setProperty("i18nSkip", true);
    bar->addWidget(methodCombo_);
    bar->addWidget(urlEdit_, 1);
    bar->addWidget(sendBtn);
    bar->addWidget(statusLabel_);
    root->addLayout(bar);

    auto *splitter = new QSplitter(Qt::Vertical);
    bodyEdit_ = new QPlainTextEdit;
    bodyEdit_->setPlaceholderText(quesail::trText(QStringLiteral("请求体 / JSON / gRPC 参数")));
    bodyEdit_->setProperty("i18nSkip", true);
    responseEdit_ = new QPlainTextEdit;
    responseEdit_->setReadOnly(true);
    responseEdit_->setProperty("i18nSkip", true);
    splitter->addWidget(bodyEdit_);
    splitter->addWidget(responseEdit_);
    root->addWidget(splitter, 1);

    connect(sendBtn, &QPushButton::clicked, this, &ApiClientPane::sendRequest);
}

void ApiClientPane::sendRequest() {
    const QString method = methodCombo_->currentText();
    const QString target = urlEdit_->text().trimmed();
    const QString body = bodyEdit_->toPlainText();
    const auto kind = profile_.driver;
    const bool tls = profile_.tls;
    statusLabel_->setText(quesail::trText(QStringLiteral("请求中")));
    QPointer<ApiClientPane> self(this);
    QThreadPool::globalInstance()->start([self, kind, method, target, body, tls] {
        try {
            QString statusText;
            QString outText;
            if (kind == quesail::DatabaseKind::WebSocket) {
                QString st, err;
                const bool ok = quesail::probeWebSocketEndpoint(target, &st, &err);
                statusText = ok ? st : err;
                outText = ok ? st : err;
            } else if (kind == quesail::DatabaseKind::Grpc) {
                if (method == QLatin1String("gRPC LIST")) {
                    QString err;
                    const QStringList svcs = quesail::listGrpcServices(target, !tls, {}, &err);
                    statusText = err.isEmpty() ? quesail::trText(QStringLiteral("%1 个服务")).arg(int(svcs.size())) : err;
                    outText = err.isEmpty() ? svcs.join(QLatin1Char('\n')) : err;
                } else {
                    const auto res = quesail::invokeGrpcUnary(target, body.section(QLatin1Char('\n'), 0, 0).trimmed(),
                                                              body.section(QLatin1Char('\n'), 1), {}, !tls);
                    statusText = res.ok ? QStringLiteral("OK") : res.error;
                    outText = res.ok ? res.output : res.error;
                }
            } else {
                quesail::ApiHttpRequest req;
                req.method = method;
                req.url = target;
                req.body = body.toUtf8();
                if (!body.trimmed().isEmpty())
                    req.headers.insert(QStringLiteral("Content-Type"), QStringLiteral("application/json"));
                const auto resp = quesail::executeApiHttpRequest(req);
                statusText = resp.error.isEmpty()
                    ? QStringLiteral("HTTP %1 · %2 ms").arg(resp.statusCode).arg(resp.elapsedMs)
                    : resp.error;
                outText = resp.error.isEmpty() ? quesail::prettyPrintJsonIfValid(resp.body) : resp.error;
            }
            QMetaObject::invokeMethod(self, [self, statusText, outText] {
                if (!self) return;
                self->statusLabel_->setText(statusText);
                self->responseEdit_->setPlainText(outText);
            }, Qt::QueuedConnection);
        } catch (...) {
        }
    });
}

} // namespace quesail::ui
