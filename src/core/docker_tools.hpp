// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

struct DockerEndpoint {
    bool useUnixSocket = false;
    QString socketPath;
    QString host;
    int port = 2375;
    bool useTls = false;
};

struct DockerApiContainerInfo {
    QString id;
    QString shortId;
    QString name;
    QString image;
    QString state;
    QString status;
    QString composeProject;
};

struct DockerImageInfo {
    QString id;
    QStringList tags;
    qint64 sizeBytes = 0;
};

struct DockerLogLine {
    int streamType = 1; // 1=stdout, 2=stderr
    QString text;
};

DockerEndpoint parseDockerEndpoint(const QString &hostOrSocket, int port, bool useTls);
QVector<DockerLogLine> demuxDockerLogFrames(const QByteArray &raw, int maxLines = 500);
QString dockerRawHttpRequest(const DockerEndpoint &endpoint,
                             const QByteArray &method,
                             const QByteArray &path,
                             const QByteArray &body = {},
                             int *statusOut = nullptr,
                             QString *errorOut = nullptr,
                             int timeoutMs = 6000);
bool pingDockerEngine(const DockerEndpoint &endpoint, QString *versionOut = nullptr, QString *errorOut = nullptr);
QVector<DockerApiContainerInfo> listDockerContainers(const DockerEndpoint &endpoint, bool all = true, QString *errorOut = nullptr);
QVector<DockerImageInfo> listDockerImages(const DockerEndpoint &endpoint, QString *errorOut = nullptr);
bool dockerContainerAction(const DockerEndpoint &endpoint, const QString &containerId, const QString &action, QString *errorOut = nullptr);
QVector<DockerLogLine> fetchDockerContainerLogs(const DockerEndpoint &endpoint, const QString &containerId, int tail = 200, QString *errorOut = nullptr);

} // namespace quesail
