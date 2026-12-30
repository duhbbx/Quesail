// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors

#include "connector_brand_badges.hpp"
#include "object_storage_pane.hpp"
#include "quesail/database.hpp"
#include "quesail/database_types.hpp"
#include "quesail/object_storage.hpp"
#include "quesail/types.hpp"

#include <QDateTime>
#include <QFile>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QTimeZone>
#include <QTreeView>
#include <QUrl>
#include <QVector>
#include <QtTest/QtTest>

namespace {

struct S3ProviderExpectation {
    quesail::DatabaseKind kind;
    quesail::ObjectStorageProvider provider;
    const char *key;
    const char *alias; // nullptr if none
    const char *expectedName;
    const char *defaultRegion;
    const char *defaultEndpoint;
    bool expectAcl;
    QStringList storageClasses;
    const char *badgeLabel;
};

QVector<S3ProviderExpectation> s3ProviderCases() {
    QVector<S3ProviderExpectation> cases;
    cases.append(S3ProviderExpectation{
        quesail::DatabaseKind::BackblazeB2,
        quesail::ObjectStorageProvider::BackblazeB2,
        "backblaze_b2",
        "b2",
        "Backblaze B2",
        "us-west-004",
        "s3.us-west-004.backblazeb2.com",
        false,
        QStringList{QStringLiteral("STANDARD")},
        "B2"
    });
    cases.append(S3ProviderExpectation{
        quesail::DatabaseKind::Wasabi,
        quesail::ObjectStorageProvider::Wasabi,
        "wasabi",
        nullptr,
        "Wasabi",
        "us-east-1",
        "s3.wasabisys.com",
        false,
        QStringList{QStringLiteral("STANDARD")},
        "WSB"
    });
    cases.append(S3ProviderExpectation{
        quesail::DatabaseKind::BaiduBos,
        quesail::ObjectStorageProvider::BaiduBos,
        "baidu_bos",
        "bos",
        "\xe7\x99\xbe\xe5\xba\xa6\xe6\x99\xba\xe8\x83\xbd\xe4\xba\x91 BOS",
        "bj",
        "s3.bj.bcebos.com",
        true,
        QStringList{QStringLiteral("STANDARD"), QStringLiteral("STANDARD_IA"),
                    QStringLiteral("COLD"), QStringLiteral("ARCHIVE")},
        "BOS"
    });
    cases.append(S3ProviderExpectation{
        quesail::DatabaseKind::JdOss,
        quesail::ObjectStorageProvider::JdOss,
        "jd_oss",
        "jdcloud_oss",
        "\xe4\xba\xac\xe4\xb8\x9c\xe4\xba\x91\xe5\xaf\xb9\xe8\xb1\xa1\xe5\xad\x98\xe5\x82\xa8 OSS",
        "cn-north-1",
        "s3.cn-north-1.jdcloud-oss.com",
        true,
        QStringList{QStringLiteral("STANDARD"), QStringLiteral("STANDARD_IA"),
                    QStringLiteral("GLACIER")},
        "JD"
    });
    return cases;
}

QDateTime fixedUtcTimestamp() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    return QDateTime(QDate(2026, 12, 15), QTime(10, 30, 0), QTimeZone::UTC);
#else
    return QDateTime(QDate(2026, 12, 15), QTime(10, 30, 0), Qt::UTC);
#endif
}

quesail::ConnectionProfile makeSmokeConnection(const S3ProviderExpectation &c) {
    quesail::ConnectionProfile p;
    p.id = QStringLiteral("smoke-") + QString::fromLatin1(c.key);
    p.name = QString::fromUtf8(c.expectedName);
    p.driver = c.kind;
    p.host = QString::fromLatin1(c.defaultEndpoint);
    p.port = quesail::objectStorageDefaultPort(c.provider);
    p.tls = quesail::objectStorageDefaultTls(c.provider);
    p.objectStorage.region = QString::fromLatin1(c.defaultRegion);
    p.objectStorage.pathStyle = quesail::objectStorageDefaultPathStyle(c.provider);
    p.objectStorage.ignoreSslErrors = false;
    // Empty credentials so the pane smoke test never sends external traffic.
    p.user.clear();
    p.password.clear();
    return p;
}

} // namespace

class S3ExtendedProvidersTest final : public QObject {
    Q_OBJECT

private slots:
    void s3ProvidersKindsKeysAndAliases();
    void s3ProvidersDefaultsPresetsAndCapabilities();
    void s3ProvidersSigV4SigningAndRegionalEndpoints();
    void s3ProvidersObjectStoragePaneSmoke();
    void brandBadgesForExtendedS3AndSftp();
    void sftpMetadataAndCapabilities();
};

void S3ExtendedProvidersTest::s3ProvidersKindsKeysAndAliases() {
    const auto cases = s3ProviderCases();
    const auto allProviders = quesail::allObjectStorageProviders();
    const auto driverInfos = quesail::objectStorageDriverInfos();

    for (int i = 0; i < int(cases.size()); ++i) {
        const S3ProviderExpectation &c = cases.at(i);
        const QString expectedKey = QString::fromLatin1(c.key);
        const QString expectedName = QString::fromUtf8(c.expectedName);

        QVERIFY2(quesail::isObjectStorage(c.kind), c.key);
        QCOMPARE(quesail::databaseKindKey(c.kind), expectedKey);
        QCOMPARE(quesail::databaseKindFromKey(expectedKey), c.kind);
        QCOMPARE(quesail::databaseKindName(c.kind), expectedName);

        QCOMPARE(quesail::objectStorageProviderForKind(c.kind), c.provider);
        QCOMPARE(quesail::objectStorageProviderKey(c.provider), expectedKey);
        QCOMPARE(quesail::objectStorageProviderFromKey(expectedKey), c.provider);
        QCOMPARE(quesail::objectStorageProviderName(c.provider), expectedName);
        QVERIFY2(allProviders.contains(c.provider), c.key);

        if (c.alias != nullptr) {
            const QString aliasStr = QString::fromLatin1(c.alias);
            QCOMPARE(quesail::objectStorageProviderFromKey(aliasStr), c.provider);
            QCOMPARE(quesail::objectStorageProviderFromKey(aliasStr.toUpper()), c.provider);
            QCOMPARE(quesail::databaseKindFromKey(aliasStr), c.kind);
        }

        bool foundDriverInfo = false;
        for (int j = 0; j < int(driverInfos.size()); ++j) {
            const auto &info = driverInfos.at(j);
            if (info.id == c.kind) {
                foundDriverInfo = true;
                QCOMPARE(info.name, expectedName);
                QCOMPARE(info.defaultPort, 443);
                break;
            }
        }
        QVERIFY2(foundDriverInfo, c.key);
    }
}

void S3ExtendedProvidersTest::s3ProvidersDefaultsPresetsAndCapabilities() {
    const auto cases = s3ProviderCases();
    for (int i = 0; i < int(cases.size()); ++i) {
        const S3ProviderExpectation &c = cases.at(i);
        const QString expectedRegion = QString::fromLatin1(c.defaultRegion);
        const QString expectedEndpoint = QString::fromLatin1(c.defaultEndpoint);

        QVERIFY2(quesail::objectStorageDefaultTls(c.provider), c.key);
        QCOMPARE(quesail::objectStorageDefaultPort(c.provider), 443);
        QCOMPARE(quesail::objectStorageDefaultRegion(c.provider), expectedRegion);
        QCOMPARE(quesail::objectStorageDefaultEndpointHint(c.provider), expectedEndpoint);
        QVERIFY2(!quesail::objectStorageDefaultPathStyle(c.provider), c.key);

        const auto presets = quesail::objectStorageRegionPresets(c.provider);
        QVERIFY2(!presets.isEmpty(), c.key);
        bool matchesDefault = false;
        for (int j = 0; j < int(presets.size()); ++j) {
            const auto &preset = presets.at(j);
            QVERIFY(!preset.region.isEmpty());
            QVERIFY(!preset.label.isEmpty());
            QVERIFY(!preset.endpoint.isEmpty());
            if (preset.region == expectedRegion && preset.endpoint == expectedEndpoint)
                matchesDefault = true;
        }
        QVERIFY2(matchesDefault, c.key);

        const auto caps = quesail::objectStorageProviderCapabilities(c.provider);
        QVERIFY2(caps.multipart, c.key);
        QVERIFY2(caps.versioning, c.key);
        QVERIFY2(caps.policy, c.key);
        QVERIFY2(caps.cors, c.key);
        QVERIFY2(caps.tagging, c.key);
        QVERIFY2(caps.storageClass, c.key);
        QCOMPARE(caps.acl, c.expectAcl);
        QCOMPARE(caps.storageClasses, c.storageClasses);
    }
}

void S3ExtendedProvidersTest::s3ProvidersSigV4SigningAndRegionalEndpoints() {
    const QDateTime ts = fixedUtcTimestamp();
    const auto cases = s3ProviderCases();

    for (int i = 0; i < int(cases.size()); ++i) {
        const S3ProviderExpectation &c = cases.at(i);
        const auto presets = quesail::objectStorageRegionPresets(c.provider);
        QVERIFY2(!presets.isEmpty(), c.key);

        for (int j = 0; j < int(presets.size()); ++j) {
            const auto &preset = presets.at(j);

            quesail::ObjectStorageProfile profile;
            profile.provider = c.provider;
            profile.endpoint = preset.endpoint;
            profile.region = preset.region;
            profile.accessKeyId = QStringLiteral("AKIA_TEST_KEY");
            profile.secretAccessKey = QStringLiteral("SECRET_TEST_VALUE");
            profile.pathStyle = quesail::objectStorageDefaultPathStyle(c.provider);
            profile.useTls = quesail::objectStorageDefaultTls(c.provider);

            const auto req = quesail::signS3Request(
                profile,
                QByteArrayLiteral("GET"),
                QStringLiteral("sample-bucket"),
                QStringLiteral("folder/report.csv"),
                QMap<QString, QString>{},
                QByteArray{},
                QByteArray{},
                ts);

            const QString expectedHost = QStringLiteral("sample-bucket.") + preset.endpoint;
            QVERIFY2(req.url.isValid(), c.key);
            QCOMPARE(req.url.scheme(), QStringLiteral("https"));
            QCOMPARE(req.url.host(), expectedHost);
            QCOMPARE(req.url.path(), QStringLiteral("/folder/report.csv"));

            const QByteArray auth = req.headers.value("authorization");
            const QByteArray expectedScope =
                QByteArrayLiteral("20261215/") + preset.region.toUtf8() +
                QByteArrayLiteral("/s3/aws4_request");
            QVERIFY2(auth.startsWith("AWS4-HMAC-SHA256 "), c.key);
            QVERIFY2(auth.contains("Credential=AKIA_TEST_KEY/" + expectedScope), c.key);
            QVERIFY2(auth.contains("SignedHeaders="), c.key);
            QVERIFY2(auth.contains("Signature="), c.key);

            QCOMPARE(req.headers.value("x-amz-date"), QByteArrayLiteral("20261215T103000Z"));
            QCOMPARE(req.headers.value("x-amz-content-sha256"),
                     QByteArrayLiteral("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
            QCOMPARE(req.headers.value("host"), expectedHost.toUtf8());

            // Also verify path-style URL construction for the default region preset.
            if (j == 0) {
                profile.pathStyle = true;
                const auto pathReq = quesail::signS3Request(
                    profile,
                    QByteArrayLiteral("PUT"),
                    QStringLiteral("sample-bucket"),
                    QStringLiteral("folder/item.json"),
                    QMap<QString, QString>{},
                    QByteArrayLiteral("{\"ok\":true}"),
                    QByteArrayLiteral("application/json"),
                    ts);
                QCOMPARE(pathReq.url.scheme(), QStringLiteral("https"));
                QCOMPARE(pathReq.url.host(), preset.endpoint);
                QCOMPARE(pathReq.url.path(), QStringLiteral("/sample-bucket/folder/item.json"));
                QVERIFY(pathReq.headers.value("authorization").startsWith("AWS4-HMAC-SHA256 "));
                QVERIFY(pathReq.headers.contains("x-amz-date"));
                QVERIFY(pathReq.headers.contains("x-amz-content-sha256"));
            }
        }
    }
}

void S3ExtendedProvidersTest::s3ProvidersObjectStoragePaneSmoke() {
    const auto cases = s3ProviderCases();
    for (int i = 0; i < int(cases.size()); ++i) {
        const S3ProviderExpectation &c = cases.at(i);
        const quesail::ConnectionProfile conn = makeSmokeConnection(c);

        ObjectStoragePane pane(conn, QStringLiteral("smoke-bucket"));
        pane.resize(1024, 680);

        auto *badge = pane.findChild<QLabel *>(QStringLiteral("objectStorageProviderBadge"));
        QVERIFY2(badge != nullptr, c.key);
        QCOMPARE(badge->text(), QString::fromUtf8(c.expectedName));

        auto *subtitle = pane.findChild<QLabel *>(QStringLiteral("objectStorageEndpointSubtitle"));
        QVERIFY2(subtitle != nullptr, c.key);
        QCOMPARE(subtitle->text(), QString::fromLatin1(c.defaultEndpoint));

        auto *grid = pane.findChild<QTreeView *>(QStringLiteral("objectStorageObjectGrid"));
        QVERIFY2(grid != nullptr, c.key);

        auto *regionEdit = pane.findChild<QLineEdit *>(QStringLiteral("objectStorageRegion"));
        QVERIFY2(regionEdit != nullptr, c.key);
        QCOMPARE(regionEdit->text(), QString::fromLatin1(c.defaultRegion));

        const QJsonObject state = pane.sessionState();
        QCOMPARE(state.value(QStringLiteral("kind")).toString(), QStringLiteral("objectStorage"));
        QCOMPARE(state.value(QStringLiteral("profileId")).toString(), conn.id);
        QCOMPARE(state.value(QStringLiteral("bucket")).toString(), QStringLiteral("smoke-bucket"));
    }
}

void S3ExtendedProvidersTest::brandBadgesForExtendedS3AndSftp() {
    const auto cases = s3ProviderCases();
    for (int i = 0; i < int(cases.size()); ++i) {
        const S3ProviderExpectation &c = cases.at(i);
        const auto badge = quesail::ui::extendedConnectorBrandBadge(c.kind);
        QVERIFY2(badge.has_value(), c.key);
        QVERIFY2(badge->colorHex != nullptr && badge->colorHex[0] != '\0', c.key);
        QVERIFY2(badge->label != nullptr && badge->label[0] != '\0', c.key);
        QCOMPARE(QString::fromLatin1(badge->label), QString::fromLatin1(c.badgeLabel));
    }

    const auto sftpBadge = quesail::ui::extendedConnectorBrandBadge(quesail::DatabaseKind::Sftp);
    QVERIFY(sftpBadge.has_value());
    QVERIFY(sftpBadge->colorHex != nullptr && sftpBadge->colorHex[0] != '\0');
    QVERIFY(sftpBadge->label != nullptr && sftpBadge->label[0] != '\0');
    QCOMPARE(QString::fromLatin1(sftpBadge->label), QStringLiteral("SFTP"));

    const QStringList allNewIconKeys{
        QStringLiteral("dragonfly"), QStringLiteral("garnet"), QStringLiteral("smb"),
        QStringLiteral("jaeger"), QStringLiteral("grafana_tempo"), QStringLiteral("schema_registry"),
        QStringLiteral("docker_registry"), QStringLiteral("nessie"), QStringLiteral("lancedb"),
        QStringLiteral("falkordb"), QStringLiteral("sftp"), QStringLiteral("feishu_bitable"),
        QStringLiteral("notion_db"), QStringLiteral("airtable"), QStringLiteral("airflow"),
        QStringLiteral("dolphinscheduler"), QStringLiteral("temporal"), QStringLiteral("backblaze_b2"),
        QStringLiteral("wasabi"), QStringLiteral("baidu_bos"), QStringLiteral("jd_oss")
    };
    for (int i = 0; i < int(allNewIconKeys.size()); ++i) {
        const QString res = QStringLiteral(":/database-icons/%1.png").arg(allNewIconKeys.at(i));
        QVERIFY2(QFile::exists(res), qPrintable(res));
    }
}

void S3ExtendedProvidersTest::sftpMetadataAndCapabilities() {
    const auto kind = quesail::DatabaseKind::Sftp;
    const auto provider = quesail::ObjectStorageProvider::Sftp;

    QVERIFY(quesail::isObjectStorage(kind));
    QCOMPARE(quesail::databaseKindKey(kind), QStringLiteral("sftp"));
    QCOMPARE(quesail::databaseKindFromKey(QStringLiteral("sftp")), kind);
    QVERIFY(!quesail::databaseKindName(kind).isEmpty());

    QCOMPARE(quesail::objectStorageProviderForKind(kind), provider);
    QCOMPARE(quesail::objectStorageProviderKey(provider), QStringLiteral("sftp"));
    QCOMPARE(quesail::objectStorageProviderFromKey(QStringLiteral("sftp")), provider);
    QVERIFY(!quesail::objectStorageProviderName(provider).isEmpty());
    QVERIFY(quesail::allObjectStorageProviders().contains(provider));

    QCOMPARE(quesail::objectStorageDefaultPort(provider), 22);
    QVERIFY(!quesail::objectStorageDefaultTls(provider));
    QVERIFY(quesail::objectStorageDefaultPathStyle(provider));
    QVERIFY(!quesail::objectStorageDefaultRegion(provider).isEmpty());
    QVERIFY(!quesail::objectStorageDefaultEndpointHint(provider).isEmpty());

    const auto presets = quesail::objectStorageRegionPresets(provider);
    QVERIFY(!presets.isEmpty());
    QVERIFY(!presets.first().region.isEmpty());
    QVERIFY(!presets.first().label.isEmpty());
    QVERIFY(!presets.first().endpoint.isEmpty());

    const auto caps = quesail::objectStorageProviderCapabilities(provider);
    QVERIFY(!caps.multipart);
    QVERIFY(!caps.versioning);
    QVERIFY(!caps.acl);
    QVERIFY(!caps.policy);
    QVERIFY(!caps.cors);
    QVERIFY(!caps.tagging);
    QVERIFY(!caps.storageClass);
    QVERIFY(caps.storageClasses.isEmpty());

    const auto driverInfos = quesail::objectStorageDriverInfos();
    bool foundSftpDriver = false;
    for (int i = 0; i < int(driverInfos.size()); ++i) {
        const auto &info = driverInfos.at(i);
        if (info.id == kind) {
            foundSftpDriver = true;
            QCOMPARE(info.defaultPort, 22);
            QVERIFY(!info.name.isEmpty());
            break;
        }
    }
    QVERIFY(foundSftpDriver);
}

QTEST_MAIN(S3ExtendedProvidersTest)
#include "s3_extended_providers_test.moc"
