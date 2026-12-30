// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "docker_tools.hpp"
#include "quesail/types.hpp"

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <optional>

namespace quesail {

struct DockerVolumeInfo {
    QString name;
    QString driver;
    QString mountpoint;
    QString scope;
    QString createdAt;
    QStringList labels;
};

struct DockerNetworkInfo {
    QString id;
    QString shortId;
    QString name;
    QString driver;
    QString scope;
    bool internal = false;
    QString subnet;
    QString gateway;
};

struct DockerContainerInspectSummary {
    QString id;
    QString name;
    QString image;
    QString state;
    QString platform;
    QString restartPolicy;
    QString createdAt;
    QStringList publishedPorts; // "containerPort -> hostIp:hostPort"
    QStringList mounts;
    QStringList networks;
    QString prettyJson; // Bounded to maxBytes (default 256 KB)
};

struct DockerSocketPreset {
    QString id;
    QString label;
    QString endpoint;
    QString runtimeKind;
    bool exists = false;
};

QVector<DockerSocketPreset> dockerSocketPresets();
QString resolveDockerSocketPresetEndpoint(const QString &presetIdOrEndpoint);

QVector<DockerVolumeInfo> parseDockerVolumesJson(const QByteArray &json);
QVector<DockerNetworkInfo> parseDockerNetworksJson(const QByteArray &json);
DockerContainerInspectSummary parseDockerContainerInspectJson(const QByteArray &json,
                                                                int maxBytes = 256 * 1024);

QVector<DockerVolumeInfo> listDockerVolumes(const DockerEndpoint &ep, QString *errorOut = nullptr);
QVector<DockerNetworkInfo> listDockerNetworks(const DockerEndpoint &ep, QString *errorOut = nullptr);
DockerContainerInspectSummary inspectDockerContainer(const DockerEndpoint &ep,
                                                     const QString &id,
                                                     QString *errorOut = nullptr);
QJsonObject inspectDockerContainerJson(const DockerEndpoint &ep,
                                       const QString &id,
                                       QString *errorOut = nullptr);
bool removeDockerVolume(const DockerEndpoint &ep,
                        const QString &name,
                        bool force = false,
                        QString *errorOut = nullptr);

// Recognizes well-known database/service container images and returns a safe
// ConnectionProfile draft populated strictly from non-secret metadata.
// Always leaves draft.password empty and never reads container env variables.
std::optional<quesail::ConnectionProfile>
detectDatabaseDraftFromContainer(const DockerApiContainerInfo &container,
                                 const QJsonObject &inspectJson);

} // namespace quesail
