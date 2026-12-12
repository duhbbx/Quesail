#include "quesail/plugin_sdk.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

namespace {

bool writeFileBytes(const QString &path, const QByteArray &bytes) {
    const QFileInfo info(path);
    if (!QDir().mkpath(info.absolutePath()))
        return false;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    return file.write(bytes) == bytes.size();
}

QString sha256Hex(const QByteArray &bytes) {
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex()).toLower();
}

} // namespace

class PluginSdkTest : public QObject {
    Q_OBJECT

private slots:
    void manifestRoundTripAndValidation() {
        quesail::PluginManifest original;
        original.id = QStringLiteral("com.quesail.sample-export");
        original.name = QStringLiteral("Sample Parquet Exporter");
        original.version = QStringLiteral("1.2.3");
        original.author = QStringLiteral("Quesail Team");
        original.description = QStringLiteral("Out-of-process exporter plugin");
        original.apiVersion = quesail::pluginHostApiVersion;
        original.executableRelPath = QStringLiteral("bin/exporter");
        original.arguments = {QStringLiteral("--stdio"), QStringLiteral("--strict")};
        original.extensionPoints = {
            quesail::PluginExtensionPoint::ExportFormat,
            quesail::PluginExtensionPoint::WorkspaceTool,
            quesail::PluginExtensionPoint::AiTool,
        };
        original.packageSha256 = QString(64, QLatin1Char('a'));
        original.ed25519SignatureHex = QString(128, QLatin1Char('b'));
        original.enabled = false;

        const QJsonObject obj = quesail::pluginManifestToJson(original);
        const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Compact);

        QString err;
        const quesail::PluginManifest parsed = quesail::parsePluginManifest(bytes, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(parsed, original);

        // Extension point key/label helpers
        QCOMPARE(quesail::pluginExtensionPointFromKey(QStringLiteral("dataSourceDriver")),
                 quesail::PluginExtensionPoint::DataSourceDriver);
        QCOMPARE(quesail::pluginExtensionPointFromKey(QStringLiteral("cell_renderer")),
                 quesail::PluginExtensionPoint::CellRenderer);
        QVERIFY(!quesail::pluginExtensionPointLabel(quesail::PluginExtensionPoint::DataSourceDriver).isEmpty());

        // Missing required fields should fail
        QString badErr;
        const quesail::PluginManifest missingId =
            quesail::parsePluginManifest(QByteArrayLiteral("{\"name\":\"NoId\",\"executableRelPath\":\"bin/p\"}"),
                                         &badErr);
        QVERIFY(!badErr.isEmpty());
        QVERIFY(missingId.id.isEmpty());

        // Unknown extension point should fail
        badErr.clear();
        quesail::parsePluginManifest(
            QByteArrayLiteral("{\"id\":\"p1\",\"name\":\"P1\",\"executableRelPath\":\"bin/p\","
                              "\"extensionPoints\":[\"unknownPoint\"]}"),
            &badErr);
        QVERIFY(!badErr.isEmpty());
    }

    void apiCompatibilityChecks() {
        QVERIFY(quesail::isPluginApiCompatible(quesail::pluginHostApiVersion));
        QVERIFY(quesail::isPluginApiCompatible(1, 1));
        QVERIFY(!quesail::isPluginApiCompatible(0, 1));
        QVERIFY(!quesail::isPluginApiCompatible(-1, 1));
        QVERIFY(!quesail::isPluginApiCompatible(2, 1));
        QVERIFY(!quesail::isPluginApiCompatible(1, 2));
    }

    void verifyValidPackageAndSignature() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());

        const QString pkgDir = temp.filePath(QStringLiteral("valid-pkg"));
        const QByteArray binBytes = QByteArrayLiteral("#!/bin/sh\necho ok\n");
        const QString exePath = QDir(pkgDir).filePath(QStringLiteral("bin/worker"));
        QVERIFY(writeFileBytes(exePath, binBytes));

        quesail::PluginManifest manifest;
        manifest.id = QStringLiteral("com.example.valid");
        manifest.name = QStringLiteral("Valid Worker");
        manifest.version = QStringLiteral("0.1.0");
        manifest.apiVersion = quesail::pluginHostApiVersion;
        manifest.executableRelPath = QStringLiteral("bin/worker");
        manifest.extensionPoints = {quesail::PluginExtensionPoint::DataSourceDriver};
        manifest.packageSha256 = sha256Hex(binBytes);
        manifest.ed25519SignatureHex = QString(128, QLatin1Char('f'));

        const QByteArray manifestBytes =
            QJsonDocument(quesail::pluginManifestToJson(manifest)).toJson(QJsonDocument::Indented);
        QVERIFY(writeFileBytes(QDir(pkgDir).filePath(QStringLiteral("manifest.json")), manifestBytes));

        const quesail::PluginVerificationResult res = quesail::verifyPluginPackage(pkgDir, true);
        QVERIFY2(res.valid, qPrintable(res.error));
        QVERIFY(res.manifestOk);
        QVERIFY(res.apiCompatible);
        QVERIFY(res.executablePresent);
        QVERIFY(res.sha256Matched);
        QVERIFY(res.signaturePresent);
        QCOMPARE(res.computedSha256, manifest.packageSha256);
    }

    void verifyRejectsPathTraversalAndTamperedBinary() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());

        // Create an outside file that "../evil" would resolve to if traversal weren't blocked
        const QString evilOutsidePath = temp.filePath(QStringLiteral("evil"));
        const QByteArray evilBytes = QByteArrayLiteral("outside-binary");
        QVERIFY(writeFileBytes(evilOutsidePath, evilBytes));

        const QString traversalDir = temp.filePath(QStringLiteral("pkg-traversal"));
        quesail::PluginManifest traversalManifest;
        traversalManifest.id = QStringLiteral("com.example.traversal");
        traversalManifest.name = QStringLiteral("Traversal");
        traversalManifest.version = QStringLiteral("1.0.0");
        traversalManifest.apiVersion = quesail::pluginHostApiVersion;
        traversalManifest.executableRelPath = QStringLiteral("../evil");
        traversalManifest.packageSha256 = sha256Hex(evilBytes);

        QVERIFY(writeFileBytes(
            QDir(traversalDir).filePath(QStringLiteral("manifest.json")),
            QJsonDocument(quesail::pluginManifestToJson(traversalManifest)).toJson(QJsonDocument::Compact)));

        const quesail::PluginVerificationResult traversalRes = quesail::verifyPluginPackage(traversalDir, false);
        QVERIFY(!traversalRes.valid);
        QVERIFY(!traversalRes.executablePresent);
        QVERIFY(!traversalRes.error.isEmpty());

        // Tampered binary SHA-256 test
        const QString tamperedDir = temp.filePath(QStringLiteral("pkg-tampered"));
        const QByteArray originalBytes = QByteArrayLiteral("trusted-binary-v1");
        const QByteArray tamperedBytes = QByteArrayLiteral("tampered-binary-v1");
        QVERIFY(writeFileBytes(QDir(tamperedDir).filePath(QStringLiteral("bin/plugin")), tamperedBytes));

        quesail::PluginManifest tamperedManifest;
        tamperedManifest.id = QStringLiteral("com.example.tampered");
        tamperedManifest.name = QStringLiteral("Tampered");
        tamperedManifest.version = QStringLiteral("1.0.0");
        tamperedManifest.apiVersion = quesail::pluginHostApiVersion;
        tamperedManifest.executableRelPath = QStringLiteral("bin/plugin");
        tamperedManifest.packageSha256 = sha256Hex(originalBytes);

        QVERIFY(writeFileBytes(
            QDir(tamperedDir).filePath(QStringLiteral("manifest.json")),
            QJsonDocument(quesail::pluginManifestToJson(tamperedManifest)).toJson(QJsonDocument::Compact)));

        const quesail::PluginVerificationResult tamperedRes = quesail::verifyPluginPackage(tamperedDir, false);
        QVERIFY(!tamperedRes.valid);
        QVERIFY(tamperedRes.manifestOk);
        QVERIFY(tamperedRes.apiCompatible);
        QVERIFY(tamperedRes.executablePresent);
        QVERIFY(!tamperedRes.sha256Matched);
        QCOMPARE(tamperedRes.computedSha256, sha256Hex(tamperedBytes));
        QVERIFY(!tamperedRes.error.isEmpty());

        // Missing required signature test
        const QString unsignedDir = temp.filePath(QStringLiteral("pkg-unsigned"));
        QVERIFY(writeFileBytes(QDir(unsignedDir).filePath(QStringLiteral("bin/plugin")), originalBytes));
        quesail::PluginManifest unsignedManifest = tamperedManifest;
        QVERIFY(writeFileBytes(
            QDir(unsignedDir).filePath(QStringLiteral("manifest.json")),
            QJsonDocument(quesail::pluginManifestToJson(unsignedManifest)).toJson(QJsonDocument::Compact)));

        const quesail::PluginVerificationResult optionalSigRes = quesail::verifyPluginPackage(unsignedDir, false);
        QVERIFY2(optionalSigRes.valid, qPrintable(optionalSigRes.error));
        QVERIFY(!optionalSigRes.signaturePresent);

        const quesail::PluginVerificationResult requiredSigRes = quesail::verifyPluginPackage(unsignedDir, true);
        QVERIFY(!requiredSigRes.valid);
        QVERIFY(!requiredSigRes.signaturePresent);
    }

    void jsonRpcFramingRoundTrip() {
        quesail::PluginRpcRequest req;
        req.id = 42;
        req.method = QStringLiteral("plugin.export");
        req.params = QJsonObject{
            {QStringLiteral("format"), QStringLiteral("parquet")},
            {QStringLiteral("limit"), 100},
        };

        const QByteArray frame = quesail::encodePluginRpcRequest(req);
        QVERIFY(frame.endsWith('\n'));
        QCOMPARE(frame.count('\n'), 1);

        QJsonParseError reqErr;
        const QJsonDocument reqDoc = QJsonDocument::fromJson(frame.trimmed(), &reqErr);
        QCOMPARE(reqErr.error, QJsonParseError::NoError);
        QVERIFY(reqDoc.isObject());
        const QJsonObject reqObj = reqDoc.object();
        QCOMPARE(reqObj.value(QStringLiteral("jsonrpc")).toString(), QStringLiteral("2.0"));
        QCOMPARE(reqObj.value(QStringLiteral("id")).toVariant().toLongLong(), 42LL);
        QCOMPARE(reqObj.value(QStringLiteral("method")).toString(), req.method);
        QCOMPARE(reqObj.value(QStringLiteral("params")).toObject(), req.params);

        // Success response
        const QByteArray okFrame = QByteArrayLiteral(
            "{\"jsonrpc\":\"2.0\",\"id\":42,\"result\":{\"writtenRows\":100,\"ok\":true}}\n");
        QString parseErr;
        const quesail::PluginRpcResponse okResp = quesail::decodePluginRpcResponse(okFrame, &parseErr);
        QVERIFY2(parseErr.isEmpty(), qPrintable(parseErr));
        QVERIFY(okResp.ok);
        QCOMPARE(okResp.id, 42LL);
        QCOMPARE(okResp.result.toObject().value(QStringLiteral("writtenRows")).toVariant().toInt(), 100);

        // Error response
        const QByteArray errFrame = QByteArrayLiteral(
            "{\"jsonrpc\":\"2.0\",\"id\":42,\"error\":{\"code\":-32601,\"message\":\"Method not found\"}}\n");
        const quesail::PluginRpcResponse errResp = quesail::decodePluginRpcResponse(errFrame, &parseErr);
        QVERIFY2(parseErr.isEmpty(), qPrintable(parseErr));
        QVERIFY(!errResp.ok);
        QCOMPARE(errResp.id, 42LL);
        QCOMPARE(errResp.errorCode, -32601);
        QCOMPARE(errResp.errorMessage, QStringLiteral("Method not found"));

        // Invalid response
        const quesail::PluginRpcResponse badResp =
            quesail::decodePluginRpcResponse(QByteArrayLiteral("{\"jsonrpc\":\"1.0\",\"id\":1}"), &parseErr);
        QVERIFY(!badResp.ok);
        QVERIFY(!parseErr.isEmpty());
    }

    void registryLoadAndSaveRoundTrip() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());

        const QString registryPath = temp.filePath(QStringLiteral("nested/plugins.json"));

        // Missing file loads cleanly as empty list
        QVector<quesail::PluginManifest> loaded;
        QString err;
        QVERIFY2(quesail::loadInstalledPlugins(registryPath, loaded, &err), qPrintable(err));
        QVERIFY(loaded.isEmpty());

        quesail::PluginManifest p1;
        p1.id = QStringLiteral("com.quesail.driver.duck");
        p1.name = QStringLiteral("Duck Connector");
        p1.version = QStringLiteral("1.0.0");
        p1.author = QStringLiteral("Quesail");
        p1.description = QStringLiteral("External driver");
        p1.apiVersion = quesail::pluginHostApiVersion;
        p1.executableRelPath = QStringLiteral("bin/duck-plugin");
        p1.arguments = {QStringLiteral("--stdio")};
        p1.extensionPoints = {quesail::PluginExtensionPoint::DataSourceDriver};
        p1.packageSha256 = QString(64, QLatin1Char('1'));
        p1.enabled = true;

        quesail::PluginManifest p2;
        p2.id = QStringLiteral("com.quesail.render.json");
        p2.name = QStringLiteral("Pretty Cell Renderer");
        p2.version = QStringLiteral("2.1.0");
        p2.apiVersion = quesail::pluginHostApiVersion;
        p2.executableRelPath = QStringLiteral("bin/cell-renderer");
        p2.extensionPoints = {quesail::PluginExtensionPoint::CellRenderer, quesail::PluginExtensionPoint::AiTool};
        p2.ed25519SignatureHex = QString(128, QLatin1Char('c'));
        p2.enabled = false;

        const QVector<quesail::PluginManifest> expected = {p1, p2};
        QVERIFY2(quesail::saveInstalledPlugins(registryPath, expected, &err), qPrintable(err));

        QVERIFY2(quesail::loadInstalledPlugins(registryPath, loaded, &err), qPrintable(err));
        QCOMPARE(loaded, expected);
    }
};

QTEST_GUILESS_MAIN(PluginSdkTest)
#include "plugin_sdk_test.moc"
