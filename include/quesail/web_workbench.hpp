// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "types.hpp"
#include <QByteArray>
#include <QObject>
#include <QString>
#include <QVector>
#include <functional>
#include <memory>

namespace quesail {

/**
 * Configuration for the self-hosted Quesail Web Workbench HTTP server.
 */
struct WebWorkbenchConfig {
    QString bindAddress = QStringLiteral("127.0.0.1");
    quint16 port = 8420;
    QString authToken;
    std::function<bool(const QString &bearerToken, QString *subjectOut)> externalTokenVerifier;
    QString dataDirectory;
    int maxResultRows = 1000;
    qint64 maxResultBytes = 4 * 1024 * 1024;
    bool readOnlyMode = true;
};

/**
 * Lightweight embedded HTTP/1.1 server exposing the self-contained Web Workbench
 * SPA and authenticated JSON endpoints for inspecting connections and running
 * bounded queries on worker threads.
 */
class WebWorkbenchServer final : public QObject {
    Q_OBJECT
public:
    explicit WebWorkbenchServer(WebWorkbenchConfig config, QObject *parent = nullptr);
    ~WebWorkbenchServer() override;

    bool start(QString *error = nullptr);
    void stop();
    bool isListening() const;
    quint16 serverPort() const;
    void setProfilesProvider(std::function<QVector<ConnectionProfile>()> provider);

    /**
     * Renders the self-contained HTML5/CSS/JS workbench SPA with zero external dependencies.
     */
    static QByteArray renderWorkbenchHtml();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace quesail
