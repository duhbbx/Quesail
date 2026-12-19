#include "quesail/auto_updater.hpp"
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

QByteArray writeTempFile(const QString &path, const QByteArray &content) {
    const QString parent = QFileInfo(path).absolutePath();
    QDir().mkpath(parent);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return {};
    file.write(content);
    file.close();
    return QCryptographicHash::hash(content, QCryptographicHash::Sha256).toHex();
}

QByteArray readFileBytes(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return file.readAll();
}

} // namespace

class AutoUpdaterTest : public QObject {
    Q_OBJECT

private slots:
    void semVerComparison() {
        QVERIFY(quesail::compareSemVer(QStringLiteral("0.59.39"), QStringLiteral("0.59.40")) < 0);
        QVERIFY(quesail::compareSemVer(QStringLiteral("0.59.40"), QStringLiteral("0.59.39")) > 0);
        QVERIFY(quesail::compareSemVer(QStringLiteral("0.59.39-beta.1"), QStringLiteral("0.59.39")) < 0);
        QVERIFY(quesail::compareSemVer(QStringLiteral("0.59.39"), QStringLiteral("0.59.39-beta.1")) > 0);
        QVERIFY(quesail::compareSemVer(QStringLiteral("0.59.99"), QStringLiteral("0.60.0")) < 0);
        QVERIFY(quesail::compareSemVer(QStringLiteral("0.59.39-beta.2"), QStringLiteral("0.59.39-beta.10")) < 0);
        QVERIFY(quesail::compareSemVer(QStringLiteral("0.59.39-alpha.1"), QStringLiteral("0.59.39-beta.1")) < 0);
        QCOMPARE(quesail::compareSemVer(QStringLiteral("v0.60.0"), QStringLiteral("0.60.0+build.42")), 0);
    }

    void manifestParsingAndPlatformSelection() {
        const QByteArray json =
            "{"
            "\"version\":\"0.60.0\",\"channel\":\"stable\","
            "\"publishedAtIso\":\"2026-12-12T00:00:00Z\","
            "\"releaseNotes\":\"### Highlights\\n- Signed auto-updater\","
            "\"artifacts\":["
            "{\"platform\":\"macos\",\"arch\":\"arm64\",\"format\":\"dmg\","
            "\"downloadUrl\":\"https://example.com/Quesail-0.60.0-arm64.dmg\","
            "\"sha256Hex\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\","
            "\"signatureHex\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\","
            "\"byteSize\":42000000},"
            "{\"platform\":\"uos\",\"arch\":\"arm64\",\"format\":\"deb\","
            "\"downloadUrl\":\"https://example.com/quesail_0.60.0_arm64.deb\","
            "\"sha256Hex\":\"cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc\","
            "\"byteSize\":38000000},"
            "{\"platform\":\"kylin\",\"arch\":\"x86_64\",\"format\":\"rpm\","
            "\"downloadUrl\":\"https://example.com/quesail-0.60.0-x86_64.rpm\","
            "\"sha256Hex\":\"dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd\","
            "\"byteSize\":39000000}"
            "]"
            "}";

        QString err;
        const quesail::ReleaseManifest manifest = quesail::parseReleaseManifest(json, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(manifest.version, QStringLiteral("0.60.0"));
        QCOMPARE(manifest.channel, quesail::UpdateChannel::Stable);
        QCOMPARE(manifest.artifacts.size(), 3);

        const auto macArt = quesail::selectArtifactForPlatform(
            manifest, QStringLiteral("macos"), QStringLiteral("arm64"));
        QVERIFY(macArt.has_value());
        QCOMPARE(macArt->format, QStringLiteral("dmg"));
        QCOMPARE(macArt->byteSize, 42000000);

        const auto uosArt = quesail::selectArtifactForPlatform(
            manifest, QStringLiteral("uos"), QStringLiteral("aarch64"));
        QVERIFY(uosArt.has_value());
        QCOMPARE(uosArt->platform, QStringLiteral("uos"));
        QCOMPARE(uosArt->format, QStringLiteral("deb"));

        const auto kylinArt = quesail::selectArtifactForPlatform(
            manifest, QStringLiteral("kylin"), QStringLiteral("amd64"));
        QVERIFY(kylinArt.has_value());
        QCOMPARE(kylinArt->platform, QStringLiteral("kylin"));
        QCOMPARE(kylinArt->format, QStringLiteral("rpm"));

        const auto avail = quesail::evaluateUpdateAvailability(
            QStringLiteral("0.59.39"), quesail::UpdateChannel::Stable,
            QStringLiteral("macos"), QStringLiteral("arm64"), json);
        QVERIFY(avail.error.isEmpty());
        QVERIFY(avail.hasUpdate);
        QCOMPARE(avail.latestVersion, QStringLiteral("0.60.0"));
        QVERIFY(avail.matchedArtifact.has_value());

        const QByteArray betaJson =
            "{"
            "\"version\":\"0.60.1-beta.1\",\"channel\":\"beta\","
            "\"artifacts\":[{"
            "\"platform\":\"macos\",\"arch\":\"arm64\",\"format\":\"dmg\","
            "\"downloadUrl\":\"https://example.com/Quesail-0.60.1-beta.1-arm64.dmg\","
            "\"sha256Hex\":\"eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee\""
            "}]"
            "}";

        const auto stableCheck = quesail::evaluateUpdateAvailability(
            QStringLiteral("0.60.0"), quesail::UpdateChannel::Stable,
            QStringLiteral("macos"), QStringLiteral("arm64"), betaJson);
        QVERIFY(!stableCheck.hasUpdate);

        const auto betaCheck = quesail::evaluateUpdateAvailability(
            QStringLiteral("0.60.0"), quesail::UpdateChannel::Beta,
            QStringLiteral("macos"), QStringLiteral("arm64"), betaJson);
        QVERIFY(betaCheck.hasUpdate);
        QCOMPARE(betaCheck.latestVersion, QStringLiteral("0.60.1-beta.1"));
    }

    void sha256VerificationPassAndTamperFail() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const QString pkgPath = dir.filePath(QStringLiteral("Quesail-0.60.0.dmg"));
        const QByteArray originalPayload("quesail-signed-release-payload-v0.60.0");
        const QString expectedHex = QString::fromLatin1(writeTempFile(pkgPath, originalPayload));
        QCOMPARE(expectedHex.size(), 64);

        const QString validSig(128, QLatin1Char('a'));
        const auto okResult = quesail::verifyFileSha256(pkgPath, expectedHex, validSig);
        QVERIFY2(okResult.sha256Valid, qPrintable(okResult.error));
        QVERIFY(okResult.signatureFormatValid);
        QCOMPARE(okResult.actualBytes, originalPayload.size());
        QCOMPARE(okResult.actualSha256Hex, expectedHex);
        QVERIFY(okResult.error.isEmpty());

        // Tamper one byte in the file on disk.
        QFile tamper(pkgPath);
        QVERIFY(tamper.open(QIODevice::ReadWrite));
        tamper.seek(0);
        tamper.write("X", 1);
        tamper.close();

        const auto failResult = quesail::verifyFileSha256(pkgPath, expectedHex, validSig);
        QVERIFY(!failResult.sha256Valid);
        QVERIFY(!failResult.error.isEmpty());
        QVERIFY(failResult.actualSha256Hex != expectedHex);

        // Invalid signature format should also be flagged.
        const auto badSigResult = quesail::verifyFileSha256(pkgPath, failResult.actualSha256Hex, QStringLiteral("not-hex!"));
        QVERIFY(badSigResult.sha256Valid);
        QVERIFY(!badSigResult.signatureFormatValid);
        QVERIFY(!badSigResult.error.isEmpty());

        // Cancelled worker verification aborts early.
        auto cancel = quesail::cancellation();
        cancel->store(true);
        const auto cancelled = quesail::verifyFileSha256Cancellable(pkgPath, expectedHex, validSig, cancel);
        QVERIFY(!cancelled.sha256Valid);
        QVERIFY(!cancelled.error.isEmpty());
    }

    void installPlanBlocksDirtyDraftsAndRunningTasks() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const QString stagedPkg = dir.filePath(QStringLiteral("staged/Quesail.bin"));
        writeTempFile(stagedPkg, "new-binary");
        const QString targetPath = dir.filePath(QStringLiteral("install/Quesail.bin"));
        const QString backupDir = dir.filePath(QStringLiteral("backups"));

        const auto blockedDrafts = quesail::planUpdateInstall(stagedPkg, targetPath, backupDir, true, false);
        QVERIFY(!blockedDrafts.ready);
        QVERIFY(!blockedDrafts.error.isEmpty());

        const auto blockedTasks = quesail::planUpdateInstall(stagedPkg, targetPath, backupDir, false, true);
        QVERIFY(!blockedTasks.ready);
        QVERIFY(!blockedTasks.error.isEmpty());

        const auto allowed = quesail::planUpdateInstall(stagedPkg, targetPath, backupDir, false, false);
        QVERIFY2(allowed.ready, qPrintable(allowed.error));
        QVERIFY(allowed.error.isEmpty());
        QVERIFY(!allowed.steps.isEmpty());
        QVERIFY(allowed.backupPath.startsWith(backupDir));
    }

    void stageAndRollbackDirectoryBundle() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const QString targetApp = dir.filePath(QStringLiteral("Applications/Quesail.app"));
        const QString stagedApp = dir.filePath(QStringLiteral("staged/Quesail.app"));
        const QString backupDir = dir.filePath(QStringLiteral("backups"));

        writeTempFile(targetApp + QStringLiteral("/Contents/Info.plist"), "version=0.59.39");
        writeTempFile(targetApp + QStringLiteral("/Contents/MacOS/Quesail"), "old-binary");

        writeTempFile(stagedApp + QStringLiteral("/Contents/Info.plist"), "version=0.60.0");
        writeTempFile(stagedApp + QStringLiteral("/Contents/MacOS/Quesail"), "new-binary");

        const auto plan = quesail::planUpdateInstall(stagedApp, targetApp, backupDir, false, false);
        QVERIFY2(plan.ready, qPrintable(plan.error));

        QString err;
        QVERIFY2(quesail::applyUpdateStage(plan, &err), qPrintable(err));
        QCOMPARE(readFileBytes(targetApp + QStringLiteral("/Contents/Info.plist")), QByteArray("version=0.60.0"));
        QCOMPARE(readFileBytes(targetApp + QStringLiteral("/Contents/MacOS/Quesail")), QByteArray("new-binary"));
        QCOMPARE(readFileBytes(plan.backupPath + QStringLiteral("/Contents/Info.plist")), QByteArray("version=0.59.39"));

        // Simulate partial/corrupt staged bundle with stray file, then roll back.
        writeTempFile(targetApp + QStringLiteral("/Contents/MacOS/Quesail"), "corrupted-binary");
        writeTempFile(targetApp + QStringLiteral("/Contents/Stray.txt"), "leftover");

        QVERIFY2(quesail::rollbackUpdateStage(plan, &err), qPrintable(err));
        QCOMPARE(readFileBytes(targetApp + QStringLiteral("/Contents/Info.plist")), QByteArray("version=0.59.39"));
        QCOMPARE(readFileBytes(targetApp + QStringLiteral("/Contents/MacOS/Quesail")), QByteArray("old-binary"));
        QVERIFY(!QFileInfo::exists(targetApp + QStringLiteral("/Contents/Stray.txt")));
    }

    void rollbackSingleFileTarget() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const QString targetFile = dir.filePath(QStringLiteral("bin/quesail.exe"));
        const QString stagedFile = dir.filePath(QStringLiteral("staged/quesail.exe"));
        const QString backupDir = dir.filePath(QStringLiteral("backups"));

        writeTempFile(targetFile, "old-exe-v0.59.39");
        writeTempFile(stagedFile, "new-exe-v0.60.0");

        const auto plan = quesail::planUpdateInstall(stagedFile, targetFile, backupDir, false, false);
        QVERIFY2(plan.ready, qPrintable(plan.error));

        QString err;
        QVERIFY2(quesail::applyUpdateStage(plan, &err), qPrintable(err));
        QCOMPARE(readFileBytes(targetFile), QByteArray("new-exe-v0.60.0"));

        QVERIFY2(quesail::rollbackUpdateStage(plan, &err), qPrintable(err));
        QCOMPARE(readFileBytes(targetFile), QByteArray("old-exe-v0.59.39"));
    }

    void cryptographicReleaseVerification() {
        const quesail::Ed25519KeyPair releaseKey = quesail::generateEd25519KeyPair();
        if (releaseKey.privateKeyHex.isEmpty())
            QSKIP("OpenSSL Ed25519 is not enabled in this build");

        const quesail::Ed25519KeyPair wrongKey = quesail::generateEd25519KeyPair();

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString pkgPath = dir.filePath(QStringLiteral("Quesail-0.61.0-arm64.dmg"));
        const QByteArray payload("quesail-release-artifact-0.61.0");
        const QString expectedHex = QString::fromLatin1(writeTempFile(pkgPath, payload)).toLower();
        QCOMPARE(expectedHex.size(), 64);

        QString signErr;
        const QString sigHex =
            quesail::signEd25519Hex(expectedHex.toLatin1(), releaseKey.privateKeyHex, &signErr);
        QVERIFY2(signErr.isEmpty(), qPrintable(signErr));
        QCOMPARE(sigHex.size(), 128);

        const auto okRes = quesail::verifyReleaseArtifactCryptographic(
            pkgPath, expectedHex, sigHex, releaseKey.publicKeyHex);
        QVERIFY2(okRes.sha256Valid && okRes.signatureCryptographicValid, qPrintable(okRes.error));
        QVERIFY(okRes.signatureFormatValid);
        QVERIFY(okRes.error.isEmpty());

        // Wrong trusted public key fails
        const auto wrongKeyRes = quesail::verifyReleaseArtifactCryptographic(
            pkgPath, expectedHex, sigHex, wrongKey.publicKeyHex);
        QVERIFY(wrongKeyRes.sha256Valid);
        QVERIFY(!wrongKeyRes.signatureCryptographicValid);
        QVERIFY(!wrongKeyRes.error.isEmpty());

        // Tampered signature fails
        QString badSig = sigHex;
        badSig[0] = (badSig.at(0) == QLatin1Char('0')) ? QLatin1Char('1') : QLatin1Char('0');
        const auto badSigRes = quesail::verifyReleaseArtifactCryptographic(
            pkgPath, expectedHex, badSig, releaseKey.publicKeyHex);
        QVERIFY(badSigRes.sha256Valid);
        QVERIFY(!badSigRes.signatureCryptographicValid);
        QVERIFY(!badSigRes.error.isEmpty());

        // Tampered file on disk fails SHA-256 and cryptographic verification
        QFile tamper(pkgPath);
        QVERIFY(tamper.open(QIODevice::ReadWrite));
        tamper.seek(0);
        tamper.write("Z", 1);
        tamper.close();
        const auto tamperedFileRes = quesail::verifyReleaseArtifactCryptographic(
            pkgPath, expectedHex, sigHex, releaseKey.publicKeyHex);
        QVERIFY(!tamperedFileRes.sha256Valid);
        QVERIFY(!tamperedFileRes.signatureCryptographicValid);
        QVERIFY(!tamperedFileRes.error.isEmpty());
    }

    void packageManagerManifestRendering() {
        quesail::PackageManagerMetadata meta;
        meta.version = QStringLiteral("0.61.0");
        meta.macosArm64Sha256 = QString(64, QLatin1Char('a'));
        meta.windowsX64Sha256 = QString(64, QLatin1Char('b'));
        meta.linuxX64Sha256 = QString(64, QLatin1Char('c'));

        const QString cask = quesail::renderHomebrewCaskFormula(meta);
        QVERIFY(cask.contains(QStringLiteral("cask \"quesail\" do")));
        QVERIFY(cask.contains(QStringLiteral("version \"0.61.0\"")));
        QVERIFY(cask.contains(meta.macosArm64Sha256));
        QVERIFY(cask.contains(QStringLiteral("Quesail-#{version}-macOS-#{arch}-Portable.zip")));

        const QString scoopText = quesail::renderScoopManifestJson(meta);
        QJsonParseError parseErr;
        const QJsonDocument scoopDoc = QJsonDocument::fromJson(scoopText.toUtf8(), &parseErr);
        QCOMPARE(parseErr.error, QJsonParseError::NoError);
        QVERIFY(scoopDoc.isObject());
        const QJsonObject root = scoopDoc.object();
        QCOMPARE(root.value(QStringLiteral("version")).toString(), QStringLiteral("0.61.0"));
        const QJsonObject arch64 =
            root.value(QStringLiteral("architecture")).toObject().value(QStringLiteral("64bit")).toObject();
        QCOMPARE(arch64.value(QStringLiteral("hash")).toString(), meta.windowsX64Sha256);
        QVERIFY(arch64.value(QStringLiteral("url")).toString().contains(QStringLiteral("Quesail-0.61.0-Win10-x64-Portable.zip")));
    }

    void artifactSelectionSkipsComponentsAndPrefersInstaller() {
        auto makeArtifact = [](const char *platform, const char *arch, const char *format, const char *file) {
            quesail::ReleaseArtifact a;
            a.platform = QString::fromLatin1(platform);
            a.arch = QString::fromLatin1(arch);
            a.format = QString::fromLatin1(format);
            a.downloadUrl = QStringLiteral("https://example.com/releases/v0.61.0/") + QString::fromLatin1(file);
            return a;
        };

        quesail::ReleaseManifest manifest;
        manifest.version = QStringLiteral("0.61.0");
        manifest.channel = quesail::UpdateChannel::Stable;
        manifest.artifacts = {
            makeArtifact("macos", "arm64", "tar.gz", "Quesail-0.61.0-Driver-Redis-macos-arm64.tar.gz"),
            makeArtifact("macos", "arm64", "tar.gz", "Quesail-0.61.0-JRE-macos-arm64.tar.gz"),
            makeArtifact("macos", "arm64", "zip", "Quesail-0.61.0-macOS-Arm-Portable.zip"),
            makeArtifact("macos", "arm64", "pkg", "Quesail-0.61.0-macOS-Arm-Setup.pkg"),
            makeArtifact("windows", "x64", "zip", "Quesail-0.61.0-Worker-Kafka-windows-x86_64.zip"),
            makeArtifact("windows", "x64", "zip", "Quesail-0.61.0-Win11-x64-Portable.zip"),
            makeArtifact("windows", "x64", "exe", "Quesail-0.61.0-Win11-x64-Setup.exe"),
        };

        const auto macArt = quesail::selectArtifactForPlatform(
            manifest, QStringLiteral("macos"), QStringLiteral("arm64"));
        QVERIFY(macArt.has_value());
        QCOMPARE(macArt->format, QStringLiteral("pkg"));
        QVERIFY(macArt->downloadUrl.endsWith(QStringLiteral("Quesail-0.61.0-macOS-Arm-Setup.pkg")));

        const auto winArt = quesail::selectArtifactForPlatform(
            manifest, QStringLiteral("windows"), QStringLiteral("x86_64"));
        QVERIFY(winArt.has_value());
        QCOMPARE(winArt->format, QStringLiteral("exe"));
        QVERIFY(winArt->downloadUrl.endsWith(QStringLiteral("Quesail-0.61.0-Win11-x64-Setup.exe")));
    }
};

QTEST_GUILESS_MAIN(AutoUpdaterTest)

#include "auto_updater_test.moc"
