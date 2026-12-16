#include "quesail/custom_jdbc_registry.hpp"
#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/driver_isolation.hpp"
#include "quesail/driver_packages.hpp"
#include "quesail/manual_jdbc_profiles.hpp"
#include "quesail/types.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

using namespace quesail;

namespace {

bool writeBytes(const QString &path, const QByteArray &bytes) {
    const QFileInfo info(path);
    if (!QDir().mkpath(info.absolutePath()))
        return false;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    return file.write(bytes) == bytes.size();
}

QString hexSha256(const QByteArray &bytes) {
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex()).toLower();
}

} // namespace

class CustomJdbcAndRegressionTest : public QObject {
    Q_OBJECT

private slots:
    void multiJarRegistryCrudAndJsonRoundTrip() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());

        const QString jar1 = temp.filePath(QStringLiteral("jars/vendor-core.jar"));
        const QString jar2 = temp.filePath(QStringLiteral("jars/vendor-auth.jar"));
        const QString jar3 = temp.filePath(QStringLiteral("jars/other-driver.jar"));
        const QByteArray b1 = QByteArrayLiteral("PK\x03\x04vendor-core-bytes");
        const QByteArray b2 = QByteArrayLiteral("PK\x03\x04vendor-auth-bytes");
        const QByteArray b3 = QByteArrayLiteral("PK\x03\x04other-driver-bytes");
        QVERIFY(writeBytes(jar1, b1));
        QVERIFY(writeBytes(jar2, b2));
        QVERIFY(writeBytes(jar3, b3));

        const QString registryPath = temp.filePath(QStringLiteral("nested/custom_jdbc_registry.json"));

        // Missing registry file loads cleanly as empty
        QVector<CustomJdbcDriverSpec> loadedSpecs;
        DriverMirrorConfig loadedMirror;
        QString err;
        QVERIFY2(loadCustomJdbcRegistry(registryPath, loadedSpecs, loadedMirror, &err), qPrintable(err));
        QVERIFY(loadedSpecs.isEmpty());
        QCOMPARE(loadedMirror, DriverMirrorConfig{});

        // Create two specs (one multi-JAR isolated, one single-JAR)
        CustomJdbcDriverSpec s1;
        s1.id = QStringLiteral("com.vendor.multi");
        s1.name = QStringLiteral("Vendor Multi-JAR Driver");
        s1.driverClass = QStringLiteral("com.vendor.jdbc.MultiDriver");
        s1.urlTemplate = QStringLiteral("jdbc:vendor://${host}:${port}/${database}?currentSchema=${schema}");
        s1.defaultPort = 15210;
        s1.versionTag = QStringLiteral("2.4.1");
        s1.jarPaths = {jar1, jar2};
        s1.jarSha256Map.insert(jar1, hexSha256(b1));
        s1.jarSha256Map.insert(jar2, hexSha256(b2));
        s1.isolatedProcess = true;
        s1.licenseNote = QStringLiteral("Proprietary Vendor License");
        s1.sampleTestSql = QStringLiteral("SELECT 1 FROM DUAL");

        CustomJdbcDriverSpec s2;
        s2.id = QStringLiteral("com.other.jdbc");
        s2.name = QStringLiteral("Other JDBC");
        s2.driverClass = QStringLiteral("com.other.Driver");
        s2.urlTemplate = QStringLiteral("jdbc:other://{host}:{port}/{database}");
        s2.defaultPort = 5432;
        s2.versionTag = QStringLiteral("1.0.0");
        s2.jarPaths = {jar3};
        s2.jarSha256Map.insert(jar3, hexSha256(b3));
        s2.isolatedProcess = false;

        DriverMirrorConfig mirror;
        mirror.allowCustomMirrors = true;
        mirror.releaseMirrorBaseUrl = QStringLiteral("https://mirror.corp.example/quesail/releases/");
        mirror.mavenMirrorBaseUrl = QStringLiteral("https://mirror.corp.example/maven2/");
        mirror.verifyTls = true;

        QVector<CustomJdbcDriverSpec> expected{s1, s2};
        QVERIFY2(saveCustomJdbcRegistry(registryPath, expected, mirror, &err), qPrintable(err));

        // Verify persisted JSON contains no credential fields
        QFile rawFile(registryPath);
        QVERIFY(rawFile.open(QIODevice::ReadOnly));
        const QByteArray rawJson = rawFile.readAll();
        QVERIFY(!rawJson.contains("password"));
        QVERIFY(!rawJson.contains("secret"));

        // Reload and verify roundtrip equality
        QVERIFY2(loadCustomJdbcRegistry(registryPath, loadedSpecs, loadedMirror, &err), qPrintable(err));
        QCOMPARE(loadedSpecs, expected);
        QCOMPARE(loadedMirror, mirror);

        // Update + delete CRUD roundtrip
        loadedSpecs[0].versionTag = QStringLiteral("2.4.2");
        loadedSpecs.removeAt(1);
        QVERIFY2(saveCustomJdbcRegistry(registryPath, loadedSpecs, loadedMirror, &err), qPrintable(err));

        QVector<CustomJdbcDriverSpec> afterUpdate;
        DriverMirrorConfig afterMirror;
        QVERIFY2(loadCustomJdbcRegistry(registryPath, afterUpdate, afterMirror, &err), qPrintable(err));
        QCOMPARE(afterUpdate.size(), 1);
        QCOMPARE(afterUpdate.first().versionTag, QStringLiteral("2.4.2"));
        QCOMPARE(afterUpdate.first().jarPaths.size(), 2);
    }

    void urlTemplateExpansionAndSpecValidation() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString jarPath = temp.filePath(QStringLiteral("driver.jar"));
        const QByteArray jarBytes = QByteArrayLiteral("PK\x03\x04valid-jar");
        QVERIFY(writeBytes(jarPath, jarBytes));

        // Both ${var} and {var} placeholders expand cleanly
        QCOMPARE(expandCustomJdbcUrl(QStringLiteral("jdbc:custom://${host}:${port}/${database}?schema=${schema}"),
                                     QStringLiteral("db.internal"), 5236, QStringLiteral("app_db"), QStringLiteral("analytics")),
                 QStringLiteral("jdbc:custom://db.internal:5236/app_db?schema=analytics"));
        QCOMPARE(expandCustomJdbcUrl(QStringLiteral("jdbc:custom://{host}:{port}/{database}/{schema}"),
                                     QStringLiteral("127.0.0.1"), 1521, QStringLiteral("FREEPDB1"), QStringLiteral("HR")),
                 QStringLiteral("jdbc:custom://127.0.0.1:1521/FREEPDB1/HR"));

        CustomJdbcDriverSpec valid;
        valid.id = QStringLiteral("custom.valid");
        valid.name = QStringLiteral("Valid Driver");
        valid.driverClass = QStringLiteral("org.example.jdbc.ValidDriver");
        valid.urlTemplate = QStringLiteral("jdbc:example://{host}:{port}/{database}");
        valid.defaultPort = 8080;
        valid.jarPaths = {jarPath};
        valid.jarSha256Map.insert(jarPath, hexSha256(jarBytes));

        QString err;
        QVERIFY2(validateCustomJdbcDriverSpec(valid, true, &err), qPrintable(err));

        // Reject missing/invalid core fields
        {
            auto bad = valid;
            bad.id.clear();
            QVERIFY(!validateCustomJdbcDriverSpec(bad, false, &err));
        }
        {
            auto bad = valid;
            bad.id = QStringLiteral("../escape");
            QVERIFY(!validateCustomJdbcDriverSpec(bad, false, &err));
        }
        {
            auto bad = valid;
            bad.name.clear();
            QVERIFY(!validateCustomJdbcDriverSpec(bad, false, &err));
        }
        {
            auto bad = valid;
            bad.driverClass = QStringLiteral("NotQualifiedDriver");
            QVERIFY(!validateCustomJdbcDriverSpec(bad, false, &err));
        }
        {
            auto bad = valid;
            bad.urlTemplate = QStringLiteral("http://not-jdbc/{host}");
            QVERIFY(!validateCustomJdbcDriverSpec(bad, false, &err));
        }
        {
            auto bad = valid;
            bad.urlTemplate = QStringLiteral("jdbc:mysql://{host}:{port}/{database}?password=secret");
            QVERIFY(!validateCustomJdbcDriverSpec(bad, false, &err));
        }
        {
            auto bad = valid;
            bad.defaultPort = 70000;
            QVERIFY(!validateCustomJdbcDriverSpec(bad, false, &err));
        }
        // Reject traversal, empty, duplicate JAR paths, and bad SHA-256
        {
            auto bad = valid;
            bad.jarPaths.clear();
            QVERIFY(!validateCustomJdbcDriverSpec(bad, false, &err));
        }
        {
            auto bad = valid;
            bad.jarPaths = {jarPath, QString()};
            QVERIFY(!validateCustomJdbcDriverSpec(bad, false, &err));
        }
        {
            auto bad = valid;
            bad.jarPaths = {jarPath, jarPath};
            QVERIFY(!validateCustomJdbcDriverSpec(bad, false, &err));
        }
        {
            auto bad = valid;
            bad.jarPaths = {QStringLiteral("/opt/drivers/../evil.jar")};
            QVERIFY(!validateCustomJdbcDriverSpec(bad, false, &err));
        }
        {
            auto bad = valid;
            bad.jarSha256Map[jarPath] = QStringLiteral("not-valid-hex");
            QVERIFY(!validateCustomJdbcDriverSpec(bad, false, &err));
        }
        {
            auto bad = valid;
            bad.jarSha256Map[jarPath] = QString(64, QLatin1Char('0'));
            QVERIFY(!validateCustomJdbcDriverSpec(bad, true, &err));
        }
    }

    void mirrorHttpsEnforcementAndAssetRewriting() {
        QString err;

        // Valid HTTPS and loopback HTTP configs
        DriverMirrorConfig httpsCfg;
        httpsCfg.allowCustomMirrors = true;
        httpsCfg.releaseMirrorBaseUrl = QStringLiteral("https://mirror.corp.example/quesail/releases/");
        httpsCfg.mavenMirrorBaseUrl = QStringLiteral("https://maven.aliyun.com/repository/central/");
        QVERIFY2(validateDriverMirrorConfig(httpsCfg, &err), qPrintable(err));

        for (const QString &loopback : {
                 QStringLiteral("http://localhost:8080/mirror/"),
                 QStringLiteral("http://127.0.0.1:9000/mirror/"),
                 QStringLiteral("http://[::1]:8443/mirror/"),
             }) {
            DriverMirrorConfig loopCfg;
            loopCfg.allowCustomMirrors = true;
            loopCfg.mavenMirrorBaseUrl = loopback;
            QVERIFY2(validateDriverMirrorConfig(loopCfg, &err), qPrintable(err));
        }

        // Reject non-loopback HTTP, non-HTTP(S) schemes, credentials, and query strings
        for (const QString &badUrl : {
                 QStringLiteral("http://mirror.corp.example/maven2/"),
                 QStringLiteral("ftp://mirror.corp.example/maven2/"),
                 QStringLiteral("https://user:pass@mirror.corp.example/maven2/"),
                 QStringLiteral("https://mirror.corp.example/maven2/?token=abc"),
             }) {
            DriverMirrorConfig badCfg;
            badCfg.mavenMirrorBaseUrl = badUrl;
            QVERIFY(!validateDriverMirrorConfig(badCfg, &err));
        }

        const QString releaseUrl = QStringLiteral(
            "https://github.com/duhbbx/Quesail/releases/download/v0.61.0/Quesail-0.61.0-JRE-macos-arm64.tar.gz");
        const QString mavenUrl = QStringLiteral(
            "https://repo.maven.apache.org/maven2/com/oracle/database/jdbc/ojdbc11/23.26.4.0.0/ojdbc11-23.26.4.0.0.jar");
        const QString clouderaUrl = QStringLiteral(
            "https://repository.cloudera.com/repository/cloudera-repos/Impala/ImpalaJDBC42/2.6.26.1031/ImpalaJDBC42-2.6.26.1031.jar");

        // Disabled custom mirrors returns original URL unchanged
        DriverMirrorConfig disabled = httpsCfg;
        disabled.allowCustomMirrors = false;
        QCOMPARE(resolveMirroredAssetUrl(releaseUrl, disabled), releaseUrl);
        QCOMPARE(resolveMirroredAssetUrl(mavenUrl, disabled), mavenUrl);

        // Enabled custom mirrors rewrites GitHub Release & Maven Central URLs
        QCOMPARE(resolveMirroredAssetUrl(releaseUrl, httpsCfg),
                 QStringLiteral("https://mirror.corp.example/quesail/releases/v0.61.0/Quesail-0.61.0-JRE-macos-arm64.tar.gz"));
        QCOMPARE(resolveMirroredAssetUrl(mavenUrl, httpsCfg),
                 QStringLiteral("https://maven.aliyun.com/repository/central/com/oracle/database/jdbc/ojdbc11/23.26.4.0.0/ojdbc11-23.26.4.0.0.jar"));
        QCOMPARE(resolveMirroredAssetUrl(clouderaUrl, httpsCfg), clouderaUrl);
    }

    void offlineDriverBundleVerificationAndTamperRejection() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());

        const QString bundleDir = temp.filePath(QStringLiteral("bundle"));
        const QByteArray jreBytes = QByteArrayLiteral("fake-jre-tarball-payload");
        const QByteArray jarBytes = QByteArrayLiteral("PK\x03\x04" "fake-ojdbc11-jar");
        QVERIFY(writeBytes(QDir(bundleDir).filePath(QStringLiteral("jre/Quesail-JRE.tar.gz")), jreBytes));
        QVERIFY(writeBytes(QDir(bundleDir).filePath(QStringLiteral("jars/ojdbc11.jar")), jarBytes));

        const QJsonObject manifestObj{
            {QStringLiteral("bundleVersion"), QStringLiteral("0.61.0")},
            {QStringLiteral("platform"), QStringLiteral("macos-arm64")},
            {QStringLiteral("entries"), QJsonArray{
                QJsonObject{
                    {QStringLiteral("id"), QStringLiteral("java")},
                    {QStringLiteral("assetName"), QStringLiteral("Quesail-JRE.tar.gz")},
                    {QStringLiteral("relativePath"), QStringLiteral("jre/Quesail-JRE.tar.gz")},
                    {QStringLiteral("sha256Hex"), hexSha256(jreBytes)},
                    {QStringLiteral("maxBytes"), 1024},
                    {QStringLiteral("isJre"), true},
                },
                QJsonObject{
                    {QStringLiteral("id"), QStringLiteral("oracle")},
                    {QStringLiteral("assetName"), QStringLiteral("ojdbc11.jar")},
                    {QStringLiteral("relativePath"), QStringLiteral("jars/ojdbc11.jar")},
                    {QStringLiteral("sha256Hex"), hexSha256(jarBytes)},
                    {QStringLiteral("maxBytes"), 1024},
                    {QStringLiteral("isJre"), false},
                },
            }},
        };

        QString err;
        const OfflineDriverBundleManifest manifest = parseOfflineDriverBundleManifest(
            QJsonDocument(manifestObj).toJson(QJsonDocument::Compact), &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(manifest.entries.size(), 2);

        // Valid bundle passes
        const OfflineBundleVerification okRes = verifyOfflineDriverBundle(bundleDir, manifest);
        QVERIFY2(okRes.valid, qPrintable(okRes.error));
        QCOMPARE(okRes.verifiedFiles, 2);
        QVERIFY(okRes.missingFiles.isEmpty());
        QVERIFY(okRes.checksumMismatches.isEmpty());

        // Tampered file fails with checksumMismatch
        QVERIFY(writeBytes(QDir(bundleDir).filePath(QStringLiteral("jars/ojdbc11.jar")),
                           QByteArrayLiteral("TAMPERED-BYTES")));
        const OfflineBundleVerification tamperRes = verifyOfflineDriverBundle(bundleDir, manifest);
        QVERIFY(!tamperRes.valid);
        QCOMPARE(tamperRes.verifiedFiles, 1);
        QCOMPARE(tamperRes.checksumMismatches, QStringList{QStringLiteral("jars/ojdbc11.jar")});

        // Missing file fails with missingFiles
        QVERIFY(QFile::remove(QDir(bundleDir).filePath(QStringLiteral("jars/ojdbc11.jar"))));
        const OfflineBundleVerification missingRes = verifyOfflineDriverBundle(bundleDir, manifest);
        QVERIFY(!missingRes.valid);
        QCOMPARE(missingRes.missingFiles, QStringList{QStringLiteral("jars/ojdbc11.jar")});

        // Path traversal rejected in both manifest parsing and verification
        const QJsonObject traversalManifestObj{
            {QStringLiteral("bundleVersion"), QStringLiteral("0.61.0")},
            {QStringLiteral("entries"), QJsonArray{
                QJsonObject{
                    {QStringLiteral("id"), QStringLiteral("evil")},
                    {QStringLiteral("relativePath"), QStringLiteral("../outside.jar")},
                    {QStringLiteral("sha256Hex"), hexSha256(jarBytes)},
                },
            }},
        };
        QString parseErr;
        (void)parseOfflineDriverBundleManifest(
            QJsonDocument(traversalManifestObj).toJson(QJsonDocument::Compact), &parseErr);
        QVERIFY(!parseErr.isEmpty());

        OfflineDriverBundleManifest directTraversal;
        directTraversal.bundleVersion = QStringLiteral("0.61.0");
        directTraversal.entries.append({QStringLiteral("evil"), QStringLiteral("outside.jar"),
                                        QStringLiteral("../outside.jar"), hexSha256(jarBytes), 1024, false});
        const OfflineBundleVerification traversalRes = verifyOfflineDriverBundle(bundleDir, directTraversal);
        QVERIFY(!traversalRes.valid);
        QVERIFY(!traversalRes.error.isEmpty());

        // Cancellation aborts cleanly
        const auto cancel = cancellation();
        cancel->store(true);
        const OfflineBundleVerification cancelRes = verifyOfflineDriverBundle(bundleDir, manifest, cancel);
        QVERIFY(!cancelRes.valid);
        QVERIFY(!cancelRes.error.isEmpty());
    }

    void deferredPriorityFiveEnginesReadinessAndBoundaries() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());

        // Without custom registry
        const QVector<PriorityEngineReadiness> baseline = inspectDeferredPriorityEnginesReadiness();
        QCOMPARE(baseline.size(), 5);

        const QVector<DatabaseKind> expectedKinds{
            DatabaseKind::Oracle,
            DatabaseKind::Dameng,
            DatabaseKind::Kingbase,
            DatabaseKind::OceanBase,
            DatabaseKind::Kafka,
        };
        for (int i = 0; i < expectedKinds.size(); ++i) {
            QCOMPARE(baseline.at(i).kind, expectedKinds.at(i));
            QVERIFY(!baseline.at(i).engineName.isEmpty());
            QVERIFY(!baseline.at(i).protocol.isEmpty());
            QVERIFY(!baseline.at(i).readinessNote.isEmpty());
            QVERIFY(!baseline.at(i).ephemeralContainerRecipe.isEmpty());
            QVERIFY(baseline.at(i).ephemeralContainerRecipe.contains(QStringLiteral("${TEST_PASSWORD}")) ||
                    baseline.at(i).kind == DatabaseKind::Kafka);
            QVERIFY(!baseline.at(i).ephemeralContainerRecipe.contains(QStringLiteral("123456")));
        }

        // Register a valid custom multi-JAR Dameng driver in a temp registry
        const QString dmJar = temp.filePath(QStringLiteral("dm/DmJdbcDriver18.jar"));
        const QByteArray dmBytes = QByteArrayLiteral("PK\x03\x04" "dm8-jdbc");
        QVERIFY(writeBytes(dmJar, dmBytes));

        CustomJdbcDriverSpec dmSpec;
        dmSpec.id = QStringLiteral("dameng-custom-dm8");
        dmSpec.name = QStringLiteral("Dameng DM8 Custom");
        dmSpec.driverClass = QStringLiteral("dm.jdbc.driver.DmDriver");
        dmSpec.urlTemplate = QStringLiteral("jdbc:dm://{host}:{port}/{database}");
        dmSpec.defaultPort = 5236;
        dmSpec.jarPaths = {dmJar};
        dmSpec.jarSha256Map.insert(dmJar, hexSha256(dmBytes));

        const QString registryPath = temp.filePath(QStringLiteral("registry.json"));
        QString err;
        QVERIFY2(saveCustomJdbcRegistry(registryPath, {dmSpec}, DriverMirrorConfig{}, &err), qPrintable(err));

        const QVector<PriorityEngineReadiness> withCustom = inspectDeferredPriorityEnginesReadiness(registryPath);
        QCOMPARE(withCustom.size(), 5);
        QCOMPARE(withCustom.at(1).kind, DatabaseKind::Dameng);
        QVERIFY(withCustom.at(1).driverReady);

        // Dialect and profile validation boundaries (no live connections)
        QCOMPARE(scriptDialect(DatabaseKind::Oracle), sql::Dialect::Oracle);
        QCOMPARE(scriptDialect(DatabaseKind::Dameng), sql::Dialect::Oracle);
        QCOMPARE(scriptDialect(DatabaseKind::Kingbase), sql::Dialect::PostgreSQL);
        QCOMPARE(scriptDialect(DatabaseKind::OceanBase), sql::Dialect::MySQL);

        ConnectionProfile manualValid;
        manualValid.driver = DatabaseKind::CustomJdbc;
        manualValid.jdbcDriverClass = QStringLiteral("dm.jdbc.driver.DmDriver");
        manualValid.jdbcConnectionUrl = QStringLiteral("jdbc:dm://127.0.0.1:5236/SYSDBA");
        manualValid.tls = false;
        validateManualJdbc(manualValid);

        ConnectionProfile manualLeak = manualValid;
        manualLeak.jdbcConnectionUrl = QStringLiteral("jdbc:dm://127.0.0.1:5236/SYSDBA?password=secret");
        QVERIFY_EXCEPTION_THROWN(validateManualJdbc(manualLeak), std::runtime_error);

        // Driver isolation descriptor check for high-risk priority engines
        ConnectionProfile kafkaProfile;
        kafkaProfile.driver = DatabaseKind::Kafka;
        const DriverIsolationDescriptor iso = describeDriverIsolation(kafkaProfile);
        QCOMPARE(iso.driver, DatabaseKind::Kafka);
        QCOMPARE(iso.risk, DriverCrashRisk::HighNativeLibrary);
    }
};

QTEST_GUILESS_MAIN(CustomJdbcAndRegressionTest)
#include "custom_jdbc_and_regression_test.moc"
