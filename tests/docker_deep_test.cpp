// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../src/core/docker_tools_ext.hpp"

#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QTemporaryDir>
#include <QtTest>
#include <atomic>
#include <thread>

using namespace quesail;

namespace {

QJsonObject makeInspectObject(const QString &name,
                              const QString &image,
                              const QString &containerPortKey,
                              const QString &hostIp,
                              const QString &hostPort,
                              const QStringList &envVars = {}) {
    QJsonObject obj;
    obj.insert(QStringLiteral("Id"), QStringLiteral("11223344556677889900aabbccddeeff"));
    obj.insert(QStringLiteral("Name"), QStringLiteral("/") + name);

    QJsonObject config;
    config.insert(QStringLiteral("Image"), image);
    if (!envVars.isEmpty()) {
        QJsonArray envArr;
        for (int i = 0; i < int(envVars.size()); ++i) {
            envArr.append(envVars.at(i));
        }
        config.insert(QStringLiteral("Env"), envArr);
    }
    obj.insert(QStringLiteral("Config"), config);

    QJsonObject ports;
    if (!containerPortKey.isEmpty()) {
        if (!hostPort.isEmpty()) {
            QJsonObject binding;
            binding.insert(QStringLiteral("HostIp"), hostIp);
            binding.insert(QStringLiteral("HostPort"), hostPort);
            QJsonArray arr;
            arr.append(binding);
            ports.insert(containerPortKey, arr);
        } else {
            ports.insert(containerPortKey, QJsonValue::Null);
        }
    }
    QJsonObject netSettings;
    netSettings.insert(QStringLiteral("Ports"), ports);
    obj.insert(QStringLiteral("NetworkSettings"), netSettings);
    return obj;
}

DockerApiContainerInfo makeContainerInfo(const QString &name, const QString &image) {
    DockerApiContainerInfo info;
    info.id = QStringLiteral("11223344556677889900aabbccddeeff");
    info.shortId = info.id.left(12);
    info.name = name;
    info.image = image;
    info.state = QStringLiteral("running");
    info.status = QStringLiteral("Up 10 minutes");
    return info;
}

} // namespace

class DockerDeepTest final : public QObject {
    Q_OBJECT

private slots:
    void parseVolumesNetworksAndInspect() {
        const QByteArray volumesJson = R"({
            "Volumes": [
                {
                    "Name": "pg_data",
                    "Driver": "local",
                    "Mountpoint": "/var/lib/docker/volumes/pg_data/_data",
                    "Scope": "local",
                    "CreatedAt": "2026-01-01T00:00:00Z",
                    "Labels": {"env": "dev", "app": "quesail"}
                }
            ]
        })";
        const auto volumes = parseDockerVolumesJson(volumesJson);
        QCOMPARE(int(volumes.size()), 1);
        QCOMPARE(volumes.at(0).name, QStringLiteral("pg_data"));
        QCOMPARE(volumes.at(0).driver, QStringLiteral("local"));
        QCOMPARE(volumes.at(0).scope, QStringLiteral("local"));
        QCOMPARE(volumes.at(0).mountpoint, QStringLiteral("/var/lib/docker/volumes/pg_data/_data"));
        QCOMPARE(volumes.at(0).createdAt, QStringLiteral("2026-01-01T00:00:00Z"));
        QCOMPARE(volumes.at(0).labels, (QStringList{QStringLiteral("app=quesail"), QStringLiteral("env=dev")}));

        const QByteArray networksJson = R"([
            {
                "Id": "abcdef0123456789abcdef0123456789",
                "Name": "app_net",
                "Driver": "bridge",
                "Scope": "local",
                "Internal": true,
                "IPAM": {
                    "Config": [{"Subnet": "172.28.0.0/16", "Gateway": "172.28.0.1"}]
                }
            }
        ])";
        const auto networks = parseDockerNetworksJson(networksJson);
        QCOMPARE(int(networks.size()), 1);
        QCOMPARE(networks.at(0).shortId, QStringLiteral("abcdef012345"));
        QCOMPARE(networks.at(0).name, QStringLiteral("app_net"));
        QCOMPARE(networks.at(0).driver, QStringLiteral("bridge"));
        QCOMPARE(networks.at(0).scope, QStringLiteral("local"));
        QVERIFY(networks.at(0).internal);
        QCOMPARE(networks.at(0).subnet, QStringLiteral("172.28.0.0/16"));
        QCOMPARE(networks.at(0).gateway, QStringLiteral("172.28.0.1"));

        const QByteArray inspectJson = R"({
            "Id": "fedcba9876543210",
            "Name": "/quesail-pg",
            "Platform": "linux",
            "Created": "2026-01-02T03:04:05Z",
            "Config": {"Image": "postgres:16"},
            "State": {"Status": "running"},
            "HostConfig": {"RestartPolicy": {"Name": "on-failure", "MaximumRetryCount": 3}},
            "NetworkSettings": {
                "Ports": {
                    "5432/tcp": [{"HostIp": "0.0.0.0", "HostPort": "15432"}],
                    "80/tcp": null
                },
                "Networks": {"bridge": {}, "app_net": {}}
            },
            "Mounts": [
                {"Type": "volume", "Name": "pg_data", "Source": "/var/lib/docker/volumes/pg_data/_data", "Destination": "/var/lib/postgresql/data", "RW": true}
            ]
        })";
        const auto summary = parseDockerContainerInspectJson(inspectJson);
        QCOMPARE(summary.name, QStringLiteral("quesail-pg"));
        QCOMPARE(summary.image, QStringLiteral("postgres:16"));
        QCOMPARE(summary.state, QStringLiteral("running"));
        QCOMPARE(summary.platform, QStringLiteral("linux"));
        QCOMPARE(summary.restartPolicy, QStringLiteral("on-failure:3"));
        QCOMPARE(summary.publishedPorts, QStringList{QStringLiteral("5432/tcp -> 0.0.0.0:15432")});
        QCOMPARE(int(summary.mounts.size()), 1);
        QCOMPARE(summary.networks, (QStringList{QStringLiteral("app_net"), QStringLiteral("bridge")}));
        QVERIFY(summary.prettyJson.contains(QLatin1Char('\n')));

        // Truncation bound test.
        const QByteArray padding(4096, 'x');
        const QByteArray largeJson = QByteArrayLiteral("{\"blob\":\"") + padding + QByteArrayLiteral("\"}");
        const int maxBytes = 128;
        const auto bounded = parseDockerContainerInspectJson(largeJson, maxBytes);
        QVERIFY(bounded.prettyJson.toUtf8().size() <= maxBytes);
        QVERIFY(!bounded.prettyJson.isEmpty());
    }

    void socketPresetsCoverRuntimesAndExpandHome() {
        const auto presets = dockerSocketPresets();
        QVERIFY(int(presets.size()) >= 5);

        bool hasDocker = false;
        bool hasOrbStack = false;
        bool hasColima = false;
        bool hasPodman = false;
        bool hasTcp = false;
        const QString home = QDir::homePath();

        for (int i = 0; i < int(presets.size()); ++i) {
            const auto &p = presets.at(i);
            QVERIFY(!p.endpoint.contains(QLatin1Char('~')));
            if (p.runtimeKind == QLatin1String("docker") && p.endpoint == QLatin1String("/var/run/docker.sock")) {
                hasDocker = true;
            } else if (p.runtimeKind == QLatin1String("orbstack") &&
                       p.endpoint == home + QLatin1String("/.orbstack/run/docker.sock")) {
                hasOrbStack = true;
            } else if (p.runtimeKind == QLatin1String("colima") &&
                       p.endpoint == home + QLatin1String("/.colima/default/docker.sock")) {
                hasColima = true;
            } else if (p.runtimeKind == QLatin1String("podman")) {
                hasPodman = true;
            } else if (p.runtimeKind == QLatin1String("tcp") && p.endpoint == QLatin1String("tcp://127.0.0.1:2375")) {
                hasTcp = true;
            }
        }
        QVERIFY(hasDocker);
        QVERIFY(hasOrbStack);
        QVERIFY(hasColima);
        QVERIFY(hasPodman);
        QVERIFY(hasTcp);

        QCOMPARE(resolveDockerSocketPresetEndpoint(QStringLiteral("~/.orbstack/run/docker.sock")),
                 home + QLatin1String("/.orbstack/run/docker.sock"));
        QCOMPARE(resolveDockerSocketPresetEndpoint(QStringLiteral("orbstack")),
                 home + QLatin1String("/.orbstack/run/docker.sock"));
        QCOMPARE(resolveDockerSocketPresetEndpoint(QStringLiteral("tcp")),
                 QStringLiteral("tcp://127.0.0.1:2375"));
    }

    void detectDatabaseDraftsAndNeverReadSecrets() {
        struct Case {
            const char *name;
            const char *image;
            const char *containerPort;
            const char *hostIp;
            const char *hostPort;
            DatabaseKind expectedKind;
            const char *expectedHost;
            int expectedPort;
            QStringList envVars;
        };

        const QVector<Case> cases{
            {"my-mysql", "mysql:8.4", "3306/tcp", "0.0.0.0", "13306", DatabaseKind::MySQL, "127.0.0.1", 13306,
             QStringList{QStringLiteral("MYSQL_ROOT_PASSWORD=supersecret")}},
            {"my-pg", "postgres:16", "5432/tcp", "::", "15432", DatabaseKind::PostgreSQL, "127.0.0.1", 15432,
             QStringList{QStringLiteral("POSTGRES_PASSWORD=topsecret")}},
            {"my-postgis", "postgis/postgis:16-3.4", "5432/tcp", "", "25432", DatabaseKind::PostgreSQL, "127.0.0.1", 25432, {}},
            {"my-timescale", "timescale/timescaledb:latest-pg16", "5432/tcp", "127.0.0.1", "35432", DatabaseKind::PostgreSQL, "127.0.0.1", 35432, {}},
            {"my-mariadb", "mariadb:11", "3306/tcp", "0.0.0.0", "13307", DatabaseKind::MariaDB, "127.0.0.1", 13307, {}},
            {"my-redis", "redis:7-alpine", "6379/tcp", "0.0.0.0", "16379", DatabaseKind::Redis, "127.0.0.1", 16379,
             QStringList{QStringLiteral("REDIS_PASSWORD=pw")}},
            {"my-valkey", "valkey/valkey:8", "6379/tcp", "127.0.0.1", "16380", DatabaseKind::Valkey, "127.0.0.1", 16380, {}},
            {"my-dragonfly", "ghcr.io/dragonflydb/dragonfly:latest", "6379/tcp", "0.0.0.0", "16381", DatabaseKind::Dragonfly, "127.0.0.1", 16381, {}},
            {"my-garnet", "ghcr.io/microsoft/garnet:latest", "3278/tcp", "0.0.0.0", "13278", DatabaseKind::Garnet, "127.0.0.1", 13278, {}},
            {"my-mongo", "mongo:7", "27017/tcp", "0.0.0.0", "27018", DatabaseKind::MongoDb, "127.0.0.1", 27018, {}},
            {"my-ch", "clickhouse/clickhouse-server:24.8", "8123/tcp", "0.0.0.0", "18123", DatabaseKind::ClickHouse, "127.0.0.1", 18123, {}},
            {"my-es", "elasticsearch:8.15.0", "9200/tcp", "0.0.0.0", "19200", DatabaseKind::Elasticsearch, "127.0.0.1", 19200, {}},
            {"my-os", "opensearchproject/opensearch:2", "9200/tcp", "0.0.0.0", "19201", DatabaseKind::OpenSearch, "127.0.0.1", 19201, {}},
            {"my-mc", "memcached:1.6", "11211/tcp", "0.0.0.0", "11212", DatabaseKind::Memcached, "127.0.0.1", 11212, {}},
            {"my-doris", "apache/doris:fe-2.1", "9030/tcp", "0.0.0.0", "19030", DatabaseKind::Doris, "127.0.0.1", 19030, {}},
            {"my-sr", "starrocks/allin1-ubuntu:3.3", "9030/tcp", "0.0.0.0", "19031", DatabaseKind::StarRocks, "127.0.0.1", 19031, {}},
            {"my-minio", "minio/minio:latest", "9000/tcp", "0.0.0.0", "19000", DatabaseKind::MinIo, "127.0.0.1", 19000, {}},
            {"my-prom", "prom/prometheus:v2.53.0", "9090/tcp", "0.0.0.0", "19090", DatabaseKind::Prometheus, "127.0.0.1", 19090, {}},
            {"my-loki", "grafana/loki:3.1.0", "3100/tcp", "0.0.0.0", "13100", DatabaseKind::GrafanaLoki, "127.0.0.1", 13100, {}}
        };

        for (int i = 0; i < int(cases.size()); ++i) {
            const auto &tc = cases.at(i);
            const auto c = makeContainerInfo(QString::fromLatin1(tc.name), QString::fromLatin1(tc.image));
            const auto inspect = makeInspectObject(
                QString::fromLatin1(tc.name),
                QString::fromLatin1(tc.image),
                QString::fromLatin1(tc.containerPort),
                QString::fromLatin1(tc.hostIp),
                QString::fromLatin1(tc.hostPort),
                tc.envVars);
            const auto draft = detectDatabaseDraftFromContainer(c, inspect);
            QVERIFY2(draft.has_value(), tc.image);
            QCOMPARE(draft->driver, tc.expectedKind);
            QCOMPARE(draft->name, QString::fromLatin1(tc.name));
            QCOMPARE(draft->host, QString::fromLatin1(tc.expectedHost));
            QCOMPARE(draft->port, tc.expectedPort);
            QVERIFY2(draft->password.isEmpty(), tc.image);
            QVERIFY(!draft->savePassword);
            QCOMPARE(draft->credentialSource, CredentialSource::Prompt);
        }

        // Unrecognized image returns nullopt.
        const auto nginxDraft = detectDatabaseDraftFromContainer(
            makeContainerInfo(QStringLiteral("web"), QStringLiteral("nginx:alpine")),
            makeInspectObject(QStringLiteral("web"), QStringLiteral("nginx:alpine"),
                              QStringLiteral("80/tcp"), QStringLiteral("0.0.0.0"), QStringLiteral("8080")));
        QVERIFY(!nginxDraft.has_value());

        // Recognized DB without published host port returns nullopt.
        const auto unpublishedPg = detectDatabaseDraftFromContainer(
            makeContainerInfo(QStringLiteral("internal-pg"), QStringLiteral("postgres:16")),
            makeInspectObject(QStringLiteral("internal-pg"), QStringLiteral("postgres:16"),
                              QStringLiteral("5432/tcp"), QString{}, QString{}));
        QVERIFY(!unpublishedPg.has_value());
    }

    void unixSocketExtendedApiMock() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString sockPath = dir.filePath(QStringLiteral("mock-docker-ext.sock"));
        QLocalServer server;
        QVERIFY(server.listen(sockPath));
        std::atomic<bool> done{false};
        std::thread srv([&] {
            while (!done.load()) {
                if (!server.waitForNewConnection(100)) continue;
                QLocalSocket *s = server.nextPendingConnection();
                if (!s->waitForReadyRead(1000)) { s->close(); continue; }
                const QByteArray req = s->readAll();
                QByteArray statusLine = "HTTP/1.1 200 OK\r\n";
                QByteArray body = "{}";
                if (req.startsWith("GET /volumes ")) {
                    body = R"({"Volumes":[{"Name":"v1","Driver":"local","Scope":"local","Mountpoint":"/m/v1"}]})";
                } else if (req.startsWith("DELETE /volumes/v1")) {
                    statusLine = "HTTP/1.1 204 No Content\r\n";
                    body.clear();
                } else if (req.startsWith("GET /networks ")) {
                    body = R"([{"Id":"1234567890abcdef","Name":"n1","Driver":"bridge","Scope":"local","Internal":false}])";
                } else if (req.startsWith("GET /containers/abc/json ")) {
                    body = R"({"Id":"abc","Name":"/db","Config":{"Image":"postgres:16"},"State":{"Status":"running"}})";
                }
                s->write(statusLine + "Content-Length: " + QByteArray::number(body.size()) +
                         "\r\nConnection: close\r\n\r\n" + body);
                s->waitForBytesWritten(1000);
                s->close();
            }
        });

        const auto ep = parseDockerEndpoint(sockPath, 0, false);
        QString err;
        const auto vols = listDockerVolumes(ep, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(int(vols.size()), 1);
        QCOMPARE(vols.at(0).name, QStringLiteral("v1"));

        const auto nets = listDockerNetworks(ep, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(int(nets.size()), 1);
        QCOMPARE(nets.at(0).name, QStringLiteral("n1"));

        const auto inspect = inspectDockerContainer(ep, QStringLiteral("abc"), &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(inspect.name, QStringLiteral("db"));
        QCOMPARE(inspect.image, QStringLiteral("postgres:16"));

        QVERIFY2(removeDockerVolume(ep, QStringLiteral("v1"), true, &err), qPrintable(err));

        done.store(true);
        srv.join();
    }
};

QTEST_MAIN(DockerDeepTest)
#include "docker_deep_test.moc"
