// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "driver_manager_pane.hpp"

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QUrl>

#include <atomic>
#include <functional>
#include <memory>

class QNetworkAccessManager;
class QNetworkReply;
class QSaveFile;
class QTemporaryDir;

namespace quesail::ui {

QUrl resolveFirebirdDownloadUrl(const QUrl& officialUrl, const DriverMirrorSettings& mirror);
QString findFirebirdRuntimeRootInPayload(const QString& payloadDir);
bool relocateFirebirdMacosDylibs(const QString& runtimeRoot, QString* errorOut);
bool installFirebirdEmbeddedFromArchive(const QString& archivePath,
                                        const QString& assetName,
                                        const QByteArray& expectedSha256,
                                        const QString& targetDir,
                                        const std::shared_ptr<std::atomic_bool>& cancel,
                                        const std::function<void(const QString&)>& onStatus,
                                        QString* errorOut);

class FirebirdEmbeddedInstaller final : public QObject {
    Q_OBJECT

public:
    explicit FirebirdEmbeddedInstaller(QObject* parent = nullptr);
    ~FirebirdEmbeddedInstaller() override;

    bool isRunning() const { return running_; }
    void start();
    void cancel();

signals:
    void progressChanged(int percent, const QString& statusText);
    void finished(bool ok, const QString& rootDir, const QString& message);

private:
    void finish(bool ok, const QString& rootDir, const QString& message);

    QNetworkAccessManager* network_ = nullptr;
    QNetworkReply* reply_ = nullptr;
    std::unique_ptr<QSaveFile> saveFile_;
    std::unique_ptr<QTemporaryDir> stageDir_;
    std::shared_ptr<std::atomic_bool> cancelFlag_;
    quint64 generation_ = 0;
    bool running_ = false;
    qint64 downloadedBytes_ = 0;
};

} // namespace quesail::ui
