// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "driver_packages.hpp"

#include <QByteArray>
#include <QString>
#include <QUrl>
#include <QVector>

#include <optional>

namespace quesail {

struct ComponentAssetEntry {
    QString packageKey;
    int protocolVersion = 0;
    QString platform;
    QString file;
    QUrl url;
    QByteArray sha256;
    qint64 sizeBytes = 0;
    QString workerVersion;
    QString engineVersion;
};

struct ComponentManifest {
    int schemaVersion = 0;
    QString publishedAt;
    QVector<ComponentAssetEntry> entries;
    bool valid = false;
};

QUrl componentsManifestUrl();
QUrl componentsManifestSignatureUrl();
QString trustedComponentsEd25519PublicKeyHex();

bool verifyComponentManifestSignature(const QByteArray &rawManifest,
                                      const QByteArray &sigBytes,
                                      const QString &publicKeyHex,
                                      QString *errorOut = nullptr);

ComponentManifest parseComponentManifest(const QByteArray &json, QString *errorOut = nullptr);

std::optional<ComponentAssetEntry> selectComponentAsset(const ComponentManifest &manifest,
                                                        DriverPackage package,
                                                        const QString &platform = {});

DriverDownload driverDownloadFromManifest(const ComponentManifest &manifest,
                                          DriverPackage package,
                                          const QString &platform = {});

bool isWorkerUpdateAvailableFromManifest(DriverPackage package,
                                         const WorkerManifest &installed,
                                         const ComponentManifest &remoteManifest,
                                         QString *remoteVersionLabelOut = nullptr,
                                         ComponentAssetEntry *selectedOut = nullptr);

int activeWorkerProcessCount(DriverPackage package);
void recordActiveWorkerProcessDelta(DriverPackage package, int delta);

} // namespace quesail
