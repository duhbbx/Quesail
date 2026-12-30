// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "docker_tools_ext.hpp"
#include "quesail/i18n.hpp"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcessEnvironment>
#include <QUrl>
#include <algorithm>

namespace quesail {
namespace {

QString expandUserHome(const QString &path) {
    const QString trimmed = path.trimmed();
    if (trimmed == QLatin1String("~")) {
        return QDir::homePath();
    }
    if (trimmed.startsWith(QLatin1String("~/"))) {
        return QDir::homePath() + trimmed.mid(1);
    }
    return trimmed;
}

QString truncateUtf8Bounded(const QByteArray &utf8, int maxBytes) {
    if (maxBytes <= 0) {
        return {};
    }
    if (utf8.size() <= maxBytes) {
        return QString::fromUtf8(utf8);
    }
    const QByteArray marker = QByteArrayLiteral("\n... [已截断]");
    const int contentBudget = (maxBytes > marker.size() + 16) ? (maxBytes - marker.size()) : maxBytes;
    int cut = qMin(contentBudget, int(utf8.size()));
    // Avoid splitting a multi-byte UTF-8 sequence.
    while (cut > 0 && (static_cast<unsigned char>(utf8.at(cut)) & 0xC0) == 0x80) {
        --cut;
    }
    QByteArray out = utf8.left(cut);
    if (maxBytes > marker.size() + 16) {
        out += marker;
    }
    return QString::fromUtf8(out);
}

QString normalizeImageRepository(const QString &rawImage) {
    QString img = rawImage.trimmed().toLower();
    const int digestPos = img.indexOf(QLatin1Char('@'));
    if (digestPos >= 0) {
        img = img.left(digestPos);
    }
    const int lastSlash = img.lastIndexOf(QLatin1Char('/'));
    const int lastColon = img.lastIndexOf(QLatin1Char(':'));
    if (lastColon > lastSlash) {
        img = img.left(lastColon);
    }
    return img;
}

QString imageBaseName(const QString &repo) {
    const int lastSlash = repo.lastIndexOf(QLatin1Char('/'));
    return (lastSlash >= 0) ? repo.mid(lastSlash + 1) : repo;
}

bool repoContainsSegment(const QString &repo, const QString &segment) {
    const QStringList parts = repo.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (int i = 0; i < int(parts.size()); ++i) {
        if (parts.at(i) == segment) {
            return true;
        }
    }
    return false;
}

struct ImageMapping {
    DatabaseKind kind = DatabaseKind::Unknown;
    int primaryContainerPort = 0;
    int fallbackContainerPort = 0;
    const char *defaultUser = "";
    const char *defaultDatabase = "";
};

std::optional<ImageMapping> matchDatabaseImage(const QString &rawImage) {
    const QString repo = normalizeImageRepository(rawImage);
    if (repo.isEmpty()) {
        return std::nullopt;
    }
    const QString base = imageBaseName(repo);

    if (base.contains(QLatin1String("timescale")) ||
        base.contains(QLatin1String("postgis")) ||
        base.contains(QLatin1String("postgres")) ||
        repoContainsSegment(repo, QStringLiteral("postgres")) ||
        repoContainsSegment(repo, QStringLiteral("postgresql"))) {
        return ImageMapping{DatabaseKind::PostgreSQL, 5432, 0, "postgres", "postgres"};
    }
    if (base.contains(QLatin1String("mariadb")) ||
        repoContainsSegment(repo, QStringLiteral("mariadb"))) {
        return ImageMapping{DatabaseKind::MariaDB, 3306, 0, "root", ""};
    }
    if (base.contains(QLatin1String("mysql")) ||
        repoContainsSegment(repo, QStringLiteral("mysql"))) {
        return ImageMapping{DatabaseKind::MySQL, 3306, 0, "root", ""};
    }
    if (base.contains(QLatin1String("dragonfly")) ||
        repoContainsSegment(repo, QStringLiteral("dragonflydb"))) {
        return ImageMapping{DatabaseKind::Dragonfly, 6379, 0, "", "0"};
    }
    if (base.contains(QLatin1String("garnet")) ||
        repoContainsSegment(repo, QStringLiteral("garnet"))) {
        return ImageMapping{DatabaseKind::Garnet, 6379, 3278, "", "0"};
    }
    if (base.contains(QLatin1String("valkey")) ||
        repoContainsSegment(repo, QStringLiteral("valkey"))) {
        return ImageMapping{DatabaseKind::Valkey, 6379, 0, "", "0"};
    }
    if (base.contains(QLatin1String("redis")) ||
        repoContainsSegment(repo, QStringLiteral("redis"))) {
        return ImageMapping{DatabaseKind::Redis, 6379, 0, "", "0"};
    }
    if (base.contains(QLatin1String("mongo")) ||
        repoContainsSegment(repo, QStringLiteral("mongodb"))) {
        return ImageMapping{DatabaseKind::MongoDb, 27017, 0, "", ""};
    }
    if (base.contains(QLatin1String("clickhouse")) ||
        repoContainsSegment(repo, QStringLiteral("clickhouse"))) {
        return ImageMapping{DatabaseKind::ClickHouse, 8123, 9000, "default", ""};
    }
    if (base.contains(QLatin1String("opensearch")) ||
        repoContainsSegment(repo, QStringLiteral("opensearch"))) {
        return ImageMapping{DatabaseKind::OpenSearch, 9200, 0, "", ""};
    }
    if (base.contains(QLatin1String("elasticsearch")) ||
        repoContainsSegment(repo, QStringLiteral("elasticsearch"))) {
        return ImageMapping{DatabaseKind::Elasticsearch, 9200, 0, "", ""};
    }
    if (base.contains(QLatin1String("memcached")) ||
        repoContainsSegment(repo, QStringLiteral("memcached"))) {
        return ImageMapping{DatabaseKind::Memcached, 11211, 0, "", ""};
    }
    if (base.contains(QLatin1String("starrocks")) ||
        repoContainsSegment(repo, QStringLiteral("starrocks"))) {
        return ImageMapping{DatabaseKind::StarRocks, 9030, 0, "root", ""};
    }
    if (base.contains(QLatin1String("doris")) ||
        repoContainsSegment(repo, QStringLiteral("doris"))) {
        return ImageMapping{DatabaseKind::Doris, 9030, 0, "root", ""};
    }
    if (base.contains(QLatin1String("minio")) ||
        repoContainsSegment(repo, QStringLiteral("minio"))) {
        return ImageMapping{DatabaseKind::MinIo, 9000, 0, "", ""};
    }
    if (base.contains(QLatin1String("prometheus")) ||
        repoContainsSegment(repo, QStringLiteral("prometheus"))) {
        return ImageMapping{DatabaseKind::Prometheus, 9090, 0, "", ""};
    }
    if (base == QLatin1String("loki") ||
        base.startsWith(QLatin1String("loki-")) ||
        repo.endsWith(QLatin1String("/loki"))) {
        return ImageMapping{DatabaseKind::GrafanaLoki, 3100, 0, "", ""};
    }
    return std::nullopt;
}

struct PublishedHostBinding {
    QString host;
    int port = 0;
};

QString normalizePublishedHostIp(const QString &rawIp) {
    const QString trimmed = rawIp.trimmed();
    if (trimmed.isEmpty() ||
        trimmed == QLatin1String("0.0.0.0") ||
        trimmed == QLatin1String("::") ||
        trimmed == QLatin1String("[::]")) {
        return QStringLiteral("127.0.0.1");
    }
    return trimmed;
}

std::optional<PublishedHostBinding> findHostBindingForPort(const QJsonObject &portsObj, int containerPort) {
    if (containerPort <= 0) {
        return std::nullopt;
    }
    const QString tcpKey = QStringLiteral("%1/tcp").arg(containerPort);
    const QString bareKey = QString::number(containerPort);
    const QStringList candidateKeys{tcpKey, bareKey};
    for (int i = 0; i < int(candidateKeys.size()); ++i) {
        const QJsonValue val = portsObj.value(candidateKeys.at(i));
        if (!val.isArray()) {
            continue;
        }
        const QJsonArray arr = val.toArray();
        for (int j = 0; j < int(arr.size()); ++j) {
            const QJsonObject entry = arr.at(j).toObject();
            bool ok = false;
            const int hostPort = entry.value(QStringLiteral("HostPort")).toString().toInt(&ok);
            if (ok && hostPort > 0 && hostPort <= 65535) {
                return PublishedHostBinding{
                    normalizePublishedHostIp(entry.value(QStringLiteral("HostIp")).toString()),
                    hostPort
                };
            }
        }
    }
    return std::nullopt;
}

std::optional<PublishedHostBinding> findAnyPublishedTcpBinding(const QJsonObject &portsObj) {
    const QStringList keys = portsObj.keys();
    for (int i = 0; i < int(keys.size()); ++i) {
        const QString key = keys.at(i);
        if (key.endsWith(QLatin1String("/udp"), Qt::CaseInsensitive)) {
            continue;
        }
        const QJsonValue val = portsObj.value(key);
        if (!val.isArray()) {
            continue;
        }
        const QJsonArray arr = val.toArray();
        for (int j = 0; j < int(arr.size()); ++j) {
            const QJsonObject entry = arr.at(j).toObject();
            bool ok = false;
            const int hostPort = entry.value(QStringLiteral("HostPort")).toString().toInt(&ok);
            if (ok && hostPort > 0 && hostPort <= 65535) {
                return PublishedHostBinding{
                    normalizePublishedHostIp(entry.value(QStringLiteral("HostIp")).toString()),
                    hostPort
                };
            }
        }
    }
    return std::nullopt;
}

QString resolvePodmanRootlessSocket() {
    const QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    const QString xdg = env.value(QStringLiteral("XDG_RUNTIME_DIR")).trimmed();
    if (!xdg.isEmpty()) {
        const QString xdgSock = xdg + QStringLiteral("/podman/podman.sock");
        if (QFileInfo::exists(xdgSock)) {
            return xdgSock;
        }
    }
    const QString machineSock = expandUserHome(QStringLiteral("~/.local/share/containers/podman/machine/podman.sock"));
    if (QFileInfo::exists(machineSock)) {
        return machineSock;
    }
    if (!xdg.isEmpty()) {
        return xdg + QStringLiteral("/podman/podman.sock");
    }
    return machineSock;
}

} // namespace

QVector<DockerSocketPreset> dockerSocketPresets() {
    QVector<DockerSocketPreset> presets;

    auto addUnixPreset = [&presets](const QString &id,
                                    const QString &label,
                                    const QString &rawPath,
                                    const QString &runtimeKind) {
        const QString expanded = expandUserHome(rawPath);
        DockerSocketPreset p;
        p.id = id;
        p.label = label;
        p.endpoint = expanded;
        p.runtimeKind = runtimeKind;
        p.exists = QFileInfo::exists(expanded);
        presets.append(p);
    };

    addUnixPreset(QStringLiteral("docker"),
                  quesail::trText(QStringLiteral("Docker Desktop")),
                  QStringLiteral("/var/run/docker.sock"),
                  QStringLiteral("docker"));
    addUnixPreset(QStringLiteral("orbstack"),
                  QStringLiteral("OrbStack"),
                  QStringLiteral("~/.orbstack/run/docker.sock"),
                  QStringLiteral("orbstack"));
    addUnixPreset(QStringLiteral("colima"),
                  QStringLiteral("Colima"),
                  QStringLiteral("~/.colima/default/docker.sock"),
                  QStringLiteral("colima"));
    addUnixPreset(QStringLiteral("podman-rootless"),
                  quesail::trText(QStringLiteral("Podman Rootless")),
                  resolvePodmanRootlessSocket(),
                  QStringLiteral("podman"));
    addUnixPreset(QStringLiteral("podman-system"),
                  quesail::trText(QStringLiteral("Podman System")),
                  QStringLiteral("/run/podman/podman.sock"),
                  QStringLiteral("podman"));

    DockerSocketPreset tcp;
    tcp.id = QStringLiteral("tcp");
    tcp.label = quesail::trText(QStringLiteral("远程 TCP"));
    tcp.endpoint = QStringLiteral("tcp://127.0.0.1:2375");
    tcp.runtimeKind = QStringLiteral("tcp");
    tcp.exists = false;
    presets.append(tcp);

    return presets;
}

QString resolveDockerSocketPresetEndpoint(const QString &presetIdOrEndpoint) {
    const QString trimmed = presetIdOrEndpoint.trimmed();
    if (trimmed.isEmpty()) {
        return QStringLiteral("/var/run/docker.sock");
    }
    const QString lower = trimmed.toLower();
    const QVector<DockerSocketPreset> presets = dockerSocketPresets();
    for (int i = 0; i < int(presets.size()); ++i) {
        if (presets.at(i).id == lower) {
            return presets.at(i).endpoint;
        }
    }
    if (lower == QLatin1String("podman")) {
        return resolvePodmanRootlessSocket();
    }
    return expandUserHome(trimmed);
}

QVector<DockerVolumeInfo> parseDockerVolumesJson(const QByteArray &json) {
    QVector<DockerVolumeInfo> out;
    const QJsonDocument doc = QJsonDocument::fromJson(json);
    if (doc.isNull()) {
        return out;
    }
    QJsonArray arr;
    if (doc.isObject()) {
        arr = doc.object().value(QStringLiteral("Volumes")).toArray();
    } else if (doc.isArray()) {
        arr = doc.array();
    } else {
        return out;
    }
    for (int i = 0; i < int(arr.size()); ++i) {
        const QJsonObject o = arr.at(i).toObject();
        DockerVolumeInfo info;
        info.name = o.value(QStringLiteral("Name")).toString();
        info.driver = o.value(QStringLiteral("Driver")).toString();
        info.mountpoint = o.value(QStringLiteral("Mountpoint")).toString();
        info.scope = o.value(QStringLiteral("Scope")).toString();
        info.createdAt = o.value(QStringLiteral("CreatedAt")).toString();
        const QJsonObject labelsObj = o.value(QStringLiteral("Labels")).toObject();
        QStringList labelKeys = labelsObj.keys();
        std::sort(labelKeys.begin(), labelKeys.end());
        for (int k = 0; k < int(labelKeys.size()); ++k) {
            const QString key = labelKeys.at(k);
            info.labels.append(QStringLiteral("%1=%2").arg(key, labelsObj.value(key).toString()));
        }
        out.append(std::move(info));
    }
    return out;
}

QVector<DockerNetworkInfo> parseDockerNetworksJson(const QByteArray &json) {
    QVector<DockerNetworkInfo> out;
    const QJsonDocument doc = QJsonDocument::fromJson(json);
    if (!doc.isArray()) {
        return out;
    }
    const QJsonArray arr = doc.array();
    for (int i = 0; i < int(arr.size()); ++i) {
        const QJsonObject o = arr.at(i).toObject();
        DockerNetworkInfo info;
        info.id = o.value(QStringLiteral("Id")).toString();
        info.shortId = info.id.left(12);
        info.name = o.value(QStringLiteral("Name")).toString();
        info.driver = o.value(QStringLiteral("Driver")).toString();
        info.scope = o.value(QStringLiteral("Scope")).toString();
        info.internal = o.value(QStringLiteral("Internal")).toBool(false);
        const QJsonArray ipamConfigs = o.value(QStringLiteral("IPAM")).toObject()
                                           .value(QStringLiteral("Config")).toArray();
        for (int c = 0; c < int(ipamConfigs.size()); ++c) {
            const QJsonObject cfg = ipamConfigs.at(c).toObject();
            const QString subnet = cfg.value(QStringLiteral("Subnet")).toString();
            const QString gateway = cfg.value(QStringLiteral("Gateway")).toString();
            if (!subnet.isEmpty() || !gateway.isEmpty()) {
                info.subnet = subnet;
                info.gateway = gateway;
                break;
            }
        }
        out.append(std::move(info));
    }
    return out;
}

DockerContainerInspectSummary parseDockerContainerInspectJson(const QByteArray &json, int maxBytes) {
    DockerContainerInspectSummary summary;
    const QJsonDocument doc = QJsonDocument::fromJson(json);
    if (!doc.isObject()) {
        summary.prettyJson = truncateUtf8Bounded(json, maxBytes);
        return summary;
    }
    const QJsonObject obj = doc.object();
    summary.id = obj.value(QStringLiteral("Id")).toString();
    summary.name = obj.value(QStringLiteral("Name")).toString();
    if (summary.name.startsWith(QLatin1Char('/'))) {
        summary.name.remove(0, 1);
    }
    const QJsonObject configObj = obj.value(QStringLiteral("Config")).toObject();
    summary.image = configObj.value(QStringLiteral("Image")).toString();
    if (summary.image.isEmpty()) {
        summary.image = obj.value(QStringLiteral("Image")).toString();
    }
    const QJsonValue stateVal = obj.value(QStringLiteral("State"));
    if (stateVal.isObject()) {
        summary.state = stateVal.toObject().value(QStringLiteral("Status")).toString();
    } else if (stateVal.isString()) {
        summary.state = stateVal.toString();
    }
    summary.platform = obj.value(QStringLiteral("Platform")).toString();
    const QJsonObject restartObj = obj.value(QStringLiteral("HostConfig")).toObject()
                                       .value(QStringLiteral("RestartPolicy")).toObject();
    summary.restartPolicy = restartObj.value(QStringLiteral("Name")).toString();
    const int maxRetry = restartObj.value(QStringLiteral("MaximumRetryCount")).toInt(0);
    if (maxRetry > 0 && !summary.restartPolicy.isEmpty()) {
        summary.restartPolicy += QStringLiteral(":%1").arg(maxRetry);
    }
    summary.createdAt = obj.value(QStringLiteral("Created")).toString();

    const QJsonObject netSettings = obj.value(QStringLiteral("NetworkSettings")).toObject();
    const QJsonObject portsObj = netSettings.value(QStringLiteral("Ports")).toObject();
    QStringList portKeys = portsObj.keys();
    std::sort(portKeys.begin(), portKeys.end());
    for (int i = 0; i < int(portKeys.size()); ++i) {
        const QString cPort = portKeys.at(i);
        const QJsonValue bindingVal = portsObj.value(cPort);
        if (!bindingVal.isArray()) {
            continue;
        }
        const QJsonArray bindings = bindingVal.toArray();
        for (int b = 0; b < int(bindings.size()); ++b) {
            const QJsonObject entry = bindings.at(b).toObject();
            const QString hostPort = entry.value(QStringLiteral("HostPort")).toString();
            if (hostPort.isEmpty()) {
                continue;
            }
            const QString rawIp = entry.value(QStringLiteral("HostIp")).toString();
            const QString hostIp = rawIp.isEmpty() ? QStringLiteral("0.0.0.0") : rawIp;
            summary.publishedPorts.append(QStringLiteral("%1 -> %2:%3").arg(cPort, hostIp, hostPort));
        }
    }

    const QJsonArray mountsArr = obj.value(QStringLiteral("Mounts")).toArray();
    for (int i = 0; i < int(mountsArr.size()); ++i) {
        const QJsonObject m = mountsArr.at(i).toObject();
        const QString type = m.value(QStringLiteral("Type")).toString();
        const QString src = m.value(QStringLiteral("Source")).toString().isEmpty()
                                ? m.value(QStringLiteral("Name")).toString()
                                : m.value(QStringLiteral("Source")).toString();
        const QString dst = m.value(QStringLiteral("Destination")).toString();
        const bool rw = m.value(QStringLiteral("RW")).toBool(true);
        summary.mounts.append(QStringLiteral("%1: %2 -> %3 (%4)")
                                  .arg(type, src, dst, rw ? QStringLiteral("rw") : QStringLiteral("ro")));
    }

    QStringList netKeys = netSettings.value(QStringLiteral("Networks")).toObject().keys();
    std::sort(netKeys.begin(), netKeys.end());
    summary.networks = netKeys;

    const QByteArray prettyBytes = QJsonDocument(obj).toJson(QJsonDocument::Indented);
    summary.prettyJson = truncateUtf8Bounded(prettyBytes, maxBytes);
    return summary;
}

QVector<DockerVolumeInfo> listDockerVolumes(const DockerEndpoint &ep, QString *errorOut) {
    int status = 0;
    const QString body = dockerRawHttpRequest(ep, "GET", "/volumes", {}, &status, errorOut);
    if (status != 200) {
        if (errorOut && errorOut->isEmpty()) {
            *errorOut = quesail::trText(QStringLiteral("获取 Docker 卷列表失败 (HTTP %1)")).arg(status);
        }
        return {};
    }
    return parseDockerVolumesJson(body.toUtf8());
}

QVector<DockerNetworkInfo> listDockerNetworks(const DockerEndpoint &ep, QString *errorOut) {
    int status = 0;
    const QString body = dockerRawHttpRequest(ep, "GET", "/networks", {}, &status, errorOut);
    if (status != 200) {
        if (errorOut && errorOut->isEmpty()) {
            *errorOut = quesail::trText(QStringLiteral("获取 Docker 网络列表失败 (HTTP %1)")).arg(status);
        }
        return {};
    }
    return parseDockerNetworksJson(body.toUtf8());
}

DockerContainerInspectSummary inspectDockerContainer(const DockerEndpoint &ep,
                                                     const QString &id,
                                                     QString *errorOut) {
    int status = 0;
    const QByteArray path = "/containers/" + QUrl::toPercentEncoding(id) + "/json";
    const QString body = dockerRawHttpRequest(ep, "GET", path, {}, &status, errorOut);
    if (status != 200) {
        if (errorOut && errorOut->isEmpty()) {
            *errorOut = quesail::trText(QStringLiteral("获取容器详情失败 (HTTP %1)")).arg(status);
        }
        return {};
    }
    return parseDockerContainerInspectJson(body.toUtf8());
}

QJsonObject inspectDockerContainerJson(const DockerEndpoint &ep,
                                       const QString &id,
                                       QString *errorOut) {
    int status = 0;
    const QByteArray path = "/containers/" + QUrl::toPercentEncoding(id) + "/json";
    const QString body = dockerRawHttpRequest(ep, "GET", path, {}, &status, errorOut);
    if (status != 200) {
        if (errorOut && errorOut->isEmpty()) {
            *errorOut = quesail::trText(QStringLiteral("获取容器详情失败 (HTTP %1)")).arg(status);
        }
        return {};
    }
    return QJsonDocument::fromJson(body.toUtf8()).object();
}

bool removeDockerVolume(const DockerEndpoint &ep,
                        const QString &name,
                        bool force,
                        QString *errorOut) {
    int status = 0;
    QByteArray path = "/volumes/" + QUrl::toPercentEncoding(name);
    if (force) {
        path += "?force=1";
    }
    dockerRawHttpRequest(ep, "DELETE", path, {}, &status, errorOut);
    if (status >= 200 && status < 300) {
        return true;
    }
    if (errorOut && errorOut->isEmpty()) {
        *errorOut = quesail::trText(QStringLiteral("删除 Docker 卷失败 (HTTP %1)")).arg(status);
    }
    return false;
}

std::optional<quesail::ConnectionProfile>
detectDatabaseDraftFromContainer(const DockerApiContainerInfo &container,
                                 const QJsonObject &inspectJson) {
    // SECURITY: Never read or parse Config.Env or any password/secret/token variables.
    QString image = container.image.trimmed();
    if (image.isEmpty()) {
        image = inspectJson.value(QStringLiteral("Config")).toObject()
                    .value(QStringLiteral("Image")).toString().trimmed();
    }
    const auto mapping = matchDatabaseImage(image);
    if (!mapping.has_value()) {
        return std::nullopt;
    }

    const QJsonObject portsObj = inspectJson.value(QStringLiteral("NetworkSettings")).toObject()
                                     .value(QStringLiteral("Ports")).toObject();
    auto binding = findHostBindingForPort(portsObj, mapping->primaryContainerPort);
    if (!binding.has_value() && mapping->fallbackContainerPort > 0) {
        binding = findHostBindingForPort(portsObj, mapping->fallbackContainerPort);
    }
    if (!binding.has_value()) {
        binding = findAnyPublishedTcpBinding(portsObj);
    }
    if (!binding.has_value()) {
        return std::nullopt;
    }

    quesail::ConnectionProfile draft;
    QString name = container.name.trimmed();
    if (name.isEmpty()) {
        name = inspectJson.value(QStringLiteral("Name")).toString().trimmed();
        if (name.startsWith(QLatin1Char('/'))) {
            name.remove(0, 1);
        }
    }
    if (name.isEmpty()) {
        name = databaseKindName(mapping->kind);
    }

    draft.name = name;
    draft.driver = mapping->kind;
    draft.host = binding->host;
    draft.port = binding->port;
    draft.user = QString::fromLatin1(mapping->defaultUser);
    draft.database = QString::fromLatin1(mapping->defaultDatabase);
    draft.password.clear();
    draft.savePassword = false;
    draft.credentialSource = CredentialSource::Prompt;
    draft.tls = false;
    return draft;
}

} // namespace quesail
