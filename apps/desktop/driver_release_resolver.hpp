// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "driver_manager_pane.hpp"
#include "quesail/component_manifest.hpp"
#include "quesail/driver_packages.hpp"

#include <QString>
#include <QUrl>
#include <atomic>
#include <functional>
#include <memory>

class QNetworkReply;
class QObject;

namespace quesail::ui {

void invalidateComponentManifestCache();

void fetchComponentManifestAsync(
    QObject *context,
    const std::function<QNetworkReply *(const QUrl &)> &sendGet,
    const std::function<bool()> &isStale,
    const std::function<void()> &clearActiveReply,
    const DriverMirrorSettings &mirror,
    bool forceRefresh,
    const std::function<void(const quesail::ComponentManifest &)> &onDone);

void finalizeWorkerManifestAfterInstall(quesail::DriverPackage package,
                                        const QString &targetDir,
                                        const QString &activatedExe,
                                        const QString &shaHex);

bool validateAndStageLocalArchive(const QString &srcPath,
                                  const QString &stagedPath,
                                  const std::shared_ptr<std::atomic_bool> &cancelFlag,
                                  QString *shaHexOut);

QString computeSha256HexFile(const QString &filePath,
                             const std::shared_ptr<std::atomic_bool> &cancelled,
                             bool *okOut);

bool isSupportedLocalWorkerArchive(const QString &filePath);

QNetworkReply *createDriverNetworkReply(QNetworkAccessManager *network,
                                        const QUrl &url,
                                        int timeoutMs = 10000);

DriverActivationOutcome activateExtractedComponentDir(
    quesail::DriverPackage activePackage,
    const QString &payloadPath,
    const QString &targetPath,
    const QString &installedRelPath,
    const QString &shaHex,
    quint64 generation,
    const std::shared_ptr<std::atomic_bool> &cancelFlag);

void resolveDriverReleaseAsset(
    QObject *context,
    const std::function<QNetworkReply *(const QUrl &)> &sendGet,
    const std::function<bool()> &isStale,
    const std::function<void()> &clearActiveReply,
    quesail::DriverPackage package,
    quesail::DriverDownload download,
    const DriverMirrorSettings &mirror,
    const std::function<void(quesail::DriverDownload)> &onResolved,
    const std::function<void(const QString &errorMessage)> &onFailed,
    const std::function<void(const QString &statusMessage)> &onProgress = {},
    const QString &releaseVersionOverride = {});

} // namespace quesail::ui
