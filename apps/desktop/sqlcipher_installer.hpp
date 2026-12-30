// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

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

QString findSqlCipherLibraryInPayload(const QString& payloadDir);

bool installSqlCipherFromArchive(const QString& archivePath,
                                 const QString& assetName,
                                 const QByteArray& expectedSha256,
                                 const QString& targetDir,
                                 const std::shared_ptr<std::atomic_bool>& cancel,
                                 const std::function<void(const QString&)>& onStatus,
                                 QString* errorOut);

class SqlCipherInstaller final : public QObject {
    Q_OBJECT

public:
    explicit SqlCipherInstaller(QObject* parent = nullptr);
    ~SqlCipherInstaller() override;

    bool isRunning() const { return running_; }
    void start();
    void cancel();

signals:
    void progressChanged(int percent, const QString& statusText);
    void finished(bool ok, const QString& libPath, const QString& message);

private:
    void beginDownload(const QUrl& downloadUrl,
                       const QString& assetName,
                       const QByteArray& expectedSha256,
                       qint64 maxBytes,
                       const QString& targetDir);
    void finish(bool ok, const QString& libPath, const QString& message);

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
