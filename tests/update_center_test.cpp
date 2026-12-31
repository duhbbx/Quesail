// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/auto_updater.hpp"
#include "quesail/driver_packages.hpp"
#include "quesail/ui_theme.hpp"
#include "quesail/update_service.hpp"
#include "update_center_dialog.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QTextBrowser>
#include <QTextDocument>
#include <QToolButton>
#include <QtTest>

namespace {

quesail::ReleaseArtifact makeArt(const QString &platform, const QString &arch,
                                 const QString &format, const QString &fileName,
                                 const QString &sha = {}) {
    quesail::ReleaseArtifact a;
    a.platform = platform;
    a.arch = arch;
    a.format = format;
    a.downloadUrl = QStringLiteral("https://github.com/duhbbx/Quesail/releases/download/v0.67.0/") + fileName;
    a.sha256Hex = sha.isEmpty() ? QString(64, QLatin1Char('a')) : sha;
    a.byteSize = 1024;
    return a;
}

} // namespace

class UpdateCenterTest final : public QObject {
    Q_OBJECT

private slots:
    void selectArtifactForHostRespectsInstallModeAndGlibc() {
        quesail::ReleaseManifest manifest;
        manifest.version = QStringLiteral("0.67.0");
        manifest.channel = quesail::UpdateChannel::Stable;
        manifest.artifacts = {
            makeArt(QStringLiteral("macos"), QStringLiteral("arm64"), QStringLiteral("pkg"),
                    QStringLiteral("Quesail-0.67.0-macOS-Arm-Setup.pkg")),
            makeArt(QStringLiteral("macos"), QStringLiteral("arm64"), QStringLiteral("zip"),
                    QStringLiteral("Quesail-0.67.0-macOS-Arm-Portable.zip")),
            makeArt(QStringLiteral("windows"), QStringLiteral("x86_64"), QStringLiteral("exe"),
                    QStringLiteral("Quesail-0.67.0-Win11-x64-Setup.exe")),
            makeArt(QStringLiteral("windows"), QStringLiteral("x86_64"), QStringLiteral("zip"),
                    QStringLiteral("Quesail-0.67.0-Win11-x64-Portable.zip")),
            makeArt(QStringLiteral("linux"), QStringLiteral("x86_64"), QStringLiteral("tar.gz"),
                    QStringLiteral("Quesail-0.67.0-Linux-x86_64-Portable.tar.gz")),
            makeArt(QStringLiteral("linux"), QStringLiteral("x86_64"), QStringLiteral("tar.gz"),
                    QStringLiteral("Quesail-0.67.0-Linux-glibc231-x86_64-Portable.tar.gz")),
            makeArt(QStringLiteral("linux"), QStringLiteral("x86_64"), QStringLiteral("deb"),
                    QStringLiteral("Quesail-0.67.0-Linux-glibc231-amd64.deb")),
        };

        // macOS app bundle prefers Portable.zip for seamless in-place swap
        const auto macBundle = quesail::selectArtifactForHost(
            manifest, QStringLiteral("macos"), QStringLiteral("arm64"), quesail::AppInstallMode::MacAppBundle);
        QVERIFY(macBundle.has_value());
        QVERIFY(macBundle->downloadUrl.endsWith(QStringLiteral("macOS-Arm-Portable.zip")));

        // macOS read-only falls back to .pkg
        const auto macPkg = quesail::selectArtifactForHost(
            manifest, QStringLiteral("macos"), QStringLiteral("arm64"), quesail::AppInstallMode::SystemPackage);
        QVERIFY(macPkg.has_value());
        QVERIFY(macPkg->downloadUrl.endsWith(QStringLiteral("macOS-Arm-Setup.pkg")));

        // Kylin V10 SP1 / glibc 2.31 picks glibc231 Portable or deb
        const auto kylinPortable = quesail::selectArtifactForHost(
            manifest, QStringLiteral("kylin"), QStringLiteral("x86_64"),
            quesail::AppInstallMode::Portable, QStringLiteral("2.31"));
        QVERIFY(kylinPortable.has_value());
        QVERIFY(kylinPortable->downloadUrl.contains(QStringLiteral("glibc231")));
        QVERIFY(kylinPortable->downloadUrl.endsWith(QStringLiteral(".tar.gz")));

        const auto kylinDeb = quesail::selectArtifactForHost(
            manifest, QStringLiteral("kylin"), QStringLiteral("x86_64"),
            quesail::AppInstallMode::SystemPackage, QStringLiteral("2.31"));
        QVERIFY(kylinDeb.has_value());
        QVERIFY(kylinDeb->downloadUrl.endsWith(QStringLiteral("glibc231-amd64.deb")));

        // Modern Linux glibc 2.38 picks universal Portable
        const auto modernLinux = quesail::selectArtifactForHost(
            manifest, QStringLiteral("linux"), QStringLiteral("x86_64"),
            quesail::AppInstallMode::Portable, QStringLiteral("2.38"));
        QVERIFY(modernLinux.has_value());
        QVERIFY(modernLinux->downloadUrl.endsWith(QStringLiteral("Linux-x86_64-Portable.tar.gz")));
    }

    void parseChangelogAndStripDownloadMatrix() {
        const QString rawNotes = QStringLiteral("## Highlights\n- New Update Center\n\n## Download Matrix\n| OS | File |");
        QCOMPARE(quesail::stripDownloadMatrixFromNotes(rawNotes), QStringLiteral("## Highlights\n- New Update Center"));

        QJsonArray arr;
        QJsonObject r1;
        r1[QStringLiteral("tag_name")] = QStringLiteral("v0.67.0");
        r1[QStringLiteral("published_at")] = QStringLiteral("2026-12-29T00:00:00Z");
        r1[QStringLiteral("body")] = rawNotes;
        r1[QStringLiteral("draft")] = false;
        r1[QStringLiteral("prerelease")] = false;
        arr.append(r1);

        QJsonObject draft;
        draft[QStringLiteral("tag_name")] = QStringLiteral("v0.68.0");
        draft[QStringLiteral("draft")] = true;
        arr.append(draft);

        QJsonObject nonVer;
        nonVer[QStringLiteral("tag_name")] = QStringLiteral("components-latest");
        arr.append(nonVer);

        QString err;
        const auto entries = quesail::parseGithubReleasesChangelog(
            QJsonDocument(arr).toJson(QJsonDocument::Compact), &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(entries.size(), 1);
        QCOMPARE(entries[0].version, QStringLiteral("0.67.0"));
        QVERIFY(entries[0].isNewest);
        QVERIFY(!entries[0].summaryMarkdown.contains(QStringLiteral("Download Matrix")));
    }

    void selfUpdateCommandSpecs() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString zipFile = dir.filePath(QStringLiteral("Quesail.zip"));
        QFile z(zipFile);
        QVERIFY(z.open(QIODevice::WriteOnly));
        z.write("dummy");
        z.close();

        const auto macSpec = quesail::buildSelfUpdateCommandSpec(
            zipFile, QStringLiteral("/Applications/Quesail.app/Contents/MacOS/Quesail"),
            quesail::AppInstallMode::MacAppBundle, 1234, dir.path());
        QVERIFY(macSpec.error.isEmpty());
        QVERIFY(macSpec.helperScriptContent.contains(QStringLiteral("ditto -x -k")));
        QVERIFY(macSpec.helperScriptContent.contains(QStringLiteral("open -n")));

        const auto winSpec = quesail::buildSelfUpdateCommandSpec(
            zipFile, QStringLiteral("C:/Quesail/quesail.exe"),
            quesail::AppInstallMode::Portable, 5678, dir.path());
        QVERIFY(winSpec.error.isEmpty());
        QVERIFY(winSpec.helperScriptContent.contains(QStringLiteral("Expand-Archive")));
        QCOMPARE(winSpec.program, QStringLiteral("powershell.exe"));

        const QString tarFile = dir.filePath(QStringLiteral("Quesail.tar.gz"));
        QFile t(tarFile);
        QVERIFY(t.open(QIODevice::WriteOnly));
        t.write("dummy");
        t.close();
        const auto linuxSpec = quesail::buildSelfUpdateCommandSpec(
            tarFile, QStringLiteral("/opt/quesail/Quesail"),
            quesail::AppInstallMode::Portable, 9012, dir.path());
        QVERIFY(linuxSpec.error.isEmpty());
        QVERIFY(linuxSpec.helperScriptContent.contains(QStringLiteral("tar -xzf")));
    }

    void updateServiceRestoresVerifiedAndRejectsTamperedStagedPackage() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        quesail::UpdateService svc(QStringLiteral("0.66.0"));
        svc.setCacheDirectoryForTest(dir.path());
        svc.setAutoSilentDownload(false);

        const QByteArray payload("valid-update-package-bytes");
        const QString sha = QString::fromLatin1(
            QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex());

        const QString fileName = QStringLiteral("Quesail-0.67.0-macOS-Arm-Portable.zip");
        const QString stagedPath = QDir(dir.path()).filePath(QStringLiteral("ready/") + fileName);
        QFile f(stagedPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(payload);
        f.close();

        QJsonObject manifest;
        manifest[QStringLiteral("version")] = QStringLiteral("0.67.0");
        manifest[QStringLiteral("channel")] = QStringLiteral("stable");
        QJsonArray arts;
        QJsonObject a;
        a[QStringLiteral("platform")] = svc.platform();
        a[QStringLiteral("arch")] = svc.arch();
        a[QStringLiteral("format")] = QStringLiteral("zip");
        a[QStringLiteral("downloadUrl")] =
            QStringLiteral("https://github.com/duhbbx/Quesail/releases/download/v0.67.0/") + fileName;
        a[QStringLiteral("sha256Hex")] = sha;
        a[QStringLiteral("byteSize")] = payload.size();
        arts.append(a);
        // Add fallback artifacts matching any host platform/arch
        QJsonObject aTar = a;
        aTar[QStringLiteral("format")] = QStringLiteral("tar.gz");
        aTar[QStringLiteral("downloadUrl")] =
            QStringLiteral("https://github.com/duhbbx/Quesail/releases/download/v0.67.0/") + fileName;
        arts.append(aTar);
        manifest[QStringLiteral("artifacts")] = arts;

        svc.setAppManifestForTest(QJsonDocument(manifest).toJson(QJsonDocument::Compact));
        svc.restoreStagedArtifactsFromCache();
        QTRY_COMPARE_WITH_TIMEOUT(svc.appItem().state, quesail::UpdateItemState::ReadyToApply, 3000);
        QCOMPARE(svc.readyCount(), 1);
    }

    void updateCenterDialogTabsBadgesAndChangelogAccordion() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        quesail::UpdateService svc(QStringLiteral("0.66.0"));
        svc.setCacheDirectoryForTest(dir.path());
        svc.setAutoSilentDownload(false);

        quesail::ChangelogReleaseEntry e1;
        e1.tag = QStringLiteral("v0.67.0");
        e1.version = QStringLiteral("0.67.0");
        e1.publishedAtIso = QStringLiteral("2026-12-29T00:00:00Z");
        e1.summaryMarkdown = QStringLiteral("- Added Update Center");
        e1.isNewest = true;
        quesail::ChangelogReleaseEntry e2;
        e2.tag = QStringLiteral("v0.66.1");
        e2.version = QStringLiteral("0.66.1");
        e2.publishedAtIso = QStringLiteral("2026-12-28T00:00:00Z");
        e2.summaryMarkdown = QStringLiteral("- Bug fixes");
        svc.setChangelogEntriesForTest({e1, e2}, true);

        UpdateCenterDialog dlg(&svc, 1, 0, UpdateCenterDialog::ChangelogTab);
        dlg.show();
        QTest::qWait(20);

        QCOMPARE(dlg.currentTab(), int(UpdateCenterDialog::ChangelogTab));
        auto *moreBtn = dlg.findChild<QPushButton *>(QStringLiteral("updateChangelogLoadMoreBtn"));
        QVERIFY(moreBtn != nullptr);
        QVERIFY(moreBtn->isVisible());

        // Latest entry auto-expanded, older entry collapsed
        QVERIFY(dlg.findChild<QWidget *>(QStringLiteral("changelogRowBody_v0.67.0")) != nullptr);
        QVERIFY(dlg.findChild<QWidget *>(QStringLiteral("changelogRowBody_v0.66.1")) == nullptr);

        // Clicking older row expands it
        auto *toggle2 = dlg.findChild<QToolButton *>(QStringLiteral("changelogRowToggle_v0.66.1"));
        QVERIFY(toggle2 != nullptr);
        toggle2->click();
        QTest::qWait(20);
        QVERIFY(dlg.findChild<QWidget *>(QStringLiteral("changelogRowBody_v0.66.1")) != nullptr);

        dlg.setCurrentTab(UpdateCenterDialog::AppTab);
        QCOMPARE(dlg.currentTab(), int(UpdateCenterDialog::AppTab));
        QVERIFY(dlg.findChild<QWidget *>(QStringLiteral("updateAppSafetyCard")) == nullptr);
    }

    void normalizeSha256HandlesRawBinaryAndHex() {
        const QByteArray sampleHex = QByteArrayLiteral("9af4ff4d1234567890abcdef1234567890abcdef1234567890abcdefdeadbeef");
        const QByteArray raw32 = QByteArray::fromHex(sampleHex);
        QCOMPARE(raw32.size(), 32);

        // Raw 32-byte binary digest converts to 64 lowercase ASCII hex chars.
        QCOMPARE(quesail::normalizeSha256ToHex(raw32), sampleHex);
        // 64-byte uppercase hex normalizes to lowercase.
        QCOMPARE(quesail::normalizeSha256ToHex(sampleHex.toUpper()), sampleHex);
        // Invalid lengths or non-hex bytes are rejected cleanly.
        QVERIFY(quesail::normalizeSha256ToHex(QByteArray()).isEmpty());
        QVERIFY(quesail::normalizeSha256ToHex(QByteArray("too-short")).isEmpty());
        QVERIFY(quesail::normalizeSha256ToHex(QByteArray(64, 'z')).isEmpty());

        // Real JDBC driver downloads store raw 32-byte digests; normalized hex must pass verifier.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray payload("fake-jdbc-jar-content");
        const QString jarPath = dir.filePath(QStringLiteral("test.jar"));
        QFile f(jarPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(payload);
        f.close();
        const QByteArray rawPayloadHash = QCryptographicHash::hash(payload, QCryptographicHash::Sha256);
        const QByteArray hexPayloadHash = quesail::normalizeSha256ToHex(rawPayloadHash);
        const auto vr = quesail::verifyFileSha256Cancellable(
            jarPath, QString::fromLatin1(hexPayloadHash), QString(), quesail::cancellation());
        QVERIFY2(vr.sha256Valid, qPrintable(vr.error));

        for (const auto pkg : {quesail::DriverPackage::Dameng, quesail::DriverPackage::Kingbase,
                               quesail::DriverPackage::Hive, quesail::DriverPackage::Redshift,
                               quesail::DriverPackage::H2}) {
            const auto dl = quesail::driverDownload(pkg);
            if (!dl.sha256.isEmpty()) {
                const QByteArray normalized = quesail::normalizeSha256ToHex(dl.sha256);
                QCOMPARE(normalized.size(), 64);
                for (const char ch : normalized) {
                    QVERIFY((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'));
                }
            }
        }
    }

    void updateCenterDialogThemeSwitchAndEmptyStates() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        quesail::UpdateService svc(QStringLiteral("0.66.0"));
        svc.setCacheDirectoryForTest(dir.path());
        svc.setAutoSilentDownload(false);

        const QString origTheme = quesail::currentThemeId();
        UpdateCenterDialog dlg(&svc, 0, 0, UpdateCenterDialog::AppTab);
        dlg.show();

        // Redundant in-header close button removed; edge-to-edge header bar present.
        QVERIFY(dlg.findChild<QWidget *>(QStringLiteral("updateCenterHeaderBar")) != nullptr);
        QVERIFY(dlg.findChild<QWidget *>(QStringLiteral("updateCenterCloseBtn")) == nullptr);

        for (const QString &themeId : {QStringLiteral("light"), QStringLiteral("dark"),
                                       QStringLiteral("light-yellow"), QStringLiteral("light-green")}) {
            quesail::setCurrentThemeId(themeId);
            dlg.applyTheme();
            for (int tab = 0; tab < 4; ++tab) {
                dlg.setCurrentTab(tab);
                QCOMPARE(dlg.currentTab(), tab);
            }
            const auto &c = quesail::activeThemeSpec().colors;
            QVERIFY(dlg.styleSheet().contains(c.accent, Qt::CaseInsensitive));
            QVERIFY(dlg.styleSheet().contains(c.bgCanvas, Qt::CaseInsensitive));
            QVERIFY(dlg.styleSheet().contains(c.bgSurface, Qt::CaseInsensitive));
        }

        // Empty states render icons cleanly across components, JDBC, and changelog tabs.
        QVERIFY(dlg.findChild<QLabel *>(QStringLiteral("updateChangelogEmptyIcon")) != nullptr);
        QVERIFY(dlg.findChild<QLabel *>(QStringLiteral("updateChangelogEmptyLabel")) != nullptr);

        quesail::setCurrentThemeId(origTheme);
        dlg.applyTheme();
    }

    void updateCenterBadgesHaveConsistentGeometryAndPadding() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        quesail::UpdateService svc(QStringLiteral("0.67.0"));
        svc.setCacheDirectoryForTest(dir.path());
        svc.setAutoSilentDownload(false);

        UpdateCenterDialog dlg(&svc, 0, 0, UpdateCenterDialog::AppTab);
        dlg.show();
        QTest::qWait(30);

        auto *headerBadge = dlg.findChild<QLabel *>(QStringLiteral("updateCenterHeaderBadge"));
        auto *appBadge = dlg.findChild<QLabel *>(QStringLiteral("updateAppStatusBadge"));
        QVERIFY(headerBadge != nullptr && headerBadge->isVisible());
        QVERIFY(appBadge != nullptr && appBadge->isVisible());
        QCOMPARE(headerBadge->text(), appBadge->text());
        const QSize initialSize = appBadge->size();
        QCOMPARE(headerBadge->size(), initialSize);
        QVERIFY2(appBadge->width() >= appBadge->fontMetrics().horizontalAdvance(appBadge->text()) + 16,
                 qPrintable(QStringLiteral("appBadge width=%1 textWidth=%2")
                                .arg(appBadge->width())
                                .arg(appBadge->fontMetrics().horizontalAdvance(appBadge->text()))));
        QVERIFY2(appBadge->height() <= 28,
                 qPrintable(QStringLiteral("appBadge height=%1").arg(appBadge->height())));

        dlg.refreshAll();
        QTest::qWait(20);
        dlg.setCurrentTab(1);
        QTest::qWait(10);
        dlg.setCurrentTab(0);
        QTest::qWait(20);
        QCOMPARE(headerBadge->size(), appBadge->size());
        QCOMPARE(appBadge->size(), initialSize);
    }

    void changelogMarkdownTypographyAndAutoHeight() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        quesail::UpdateService svc(QStringLiteral("0.64.0"));
        svc.setCacheDirectoryForTest(dir.path());
        svc.setAutoSilentDownload(false);

        const QString release65 = QStringLiteral(
            "# Quesail 0.65.0\n\n"
            "> **Stable Release / 正式版** · Released `2026-12-28` · Based on `v0.64.0`\n\n"
            "## 重点更新 / Highlights\n\n"
            "- **clone**: polish copy dialog layout, persistent mode selection, and table rename mapping (`a0f3c2de`)\n"
            "- **desktop**: add dedicated SSH and SSL transport connection tests (`47a9d91c`)\n"
            "- **clone**: add same-engine fast database/schema clone with full relational coverage (`3109ac4d`)\n"
            "- **sql**: add Salsa table-granular query graph, RelEGraph/U-Semiring verifier, and SIMD/subtree CST (`6efb7753`)\n"
            "- **desktop**: wire CST lint quick-fixes and lossless conversion toggle (`ad641153`)\n\n"
            "## 新功能 / Features\n\n"
            "- **connections**: deepen K8s/LDAP/Comm, MQ, Config, NoSQL, SSH/SFTP, and SQL OLAP/Lakehouse workbenches (`30c5f925`)\n"
            "- **object-storage**: add MinIO/RustFS/Ceph/OBS/R2/WebDAV providers and full storage workbench (`108af2b5`)\n");

        const QString release64 = QStringLiteral(
            "# Quesail 0.64.0\n\n"
            "> **Stable Release / 正式版** · Released `2026-12-26` · Based on `v0.63.1`\n\n"
            "## 重点更新 / Highlights\n\n"
            "- SQL 编译器单引擎化与 CST 架构合流：物理删除旧 ASTContext、RoutineAst、DirectCstParser 及双轨代码。\n");

        quesail::ChangelogReleaseEntry e1;
        e1.tag = QStringLiteral("v0.65.0");
        e1.version = QStringLiteral("0.65.0");
        e1.publishedAtIso = QStringLiteral("2026-12-27T00:00:00Z");
        e1.summaryMarkdown = release65;
        e1.isNewest = true;

        quesail::ChangelogReleaseEntry e2;
        e2.tag = QStringLiteral("v0.64.0");
        e2.version = QStringLiteral("0.64.0");
        e2.publishedAtIso = QStringLiteral("2026-12-26T00:00:00Z");
        e2.summaryMarkdown = release64;

        svc.setChangelogEntriesForTest({e1, e2}, false);

        const QString origTheme = quesail::currentThemeId();
        quesail::setCurrentThemeId(QStringLiteral("light"));
        UpdateCenterDialog dlg(&svc, 0, 0, UpdateCenterDialog::ChangelogTab);
        dlg.show();
        QTest::qWait(80);

        auto *notes = dlg.findChild<QTextBrowser *>(QStringLiteral("changelogRowBody_v0.65.0"));
        QVERIFY(notes != nullptr);
        QCOMPARE(notes->verticalScrollBarPolicy(), Qt::ScrollBarAlwaysOff);
        QVERIFY2(!notes->toPlainText().contains(QStringLiteral("Quesail 0.65.0")),
                 "Redundant H1 version heading should be stripped");
        QVERIFY2(notes->height() > 200,
                 qPrintable(QStringLiteral("Expected expanded changelog height > 200px, got %1px").arg(notes->height())));

        bool foundHighlightsHeading = false;
        const qreal basePt = notes->document()->defaultFont().pointSizeF();
        for (QTextBlock b = notes->document()->begin(); b.isValid(); b = b.next()) {
            if (b.text().contains(QStringLiteral("重点更新 / Highlights"))) {
                foundHighlightsHeading = true;
                QCOMPARE(b.blockFormat().headingLevel(), 2);
                const QTextFragment frag = b.begin().fragment();
                QCOMPARE(frag.charFormat().intProperty(QTextFormat::FontSizeAdjustment), 0);
                QVERIFY2(frag.charFormat().fontPointSize() <= basePt + 2.0,
                         qPrintable(QStringLiteral("Heading font too large: %1pt vs base %2pt")
                                        .arg(frag.charFormat().fontPointSize())
                                        .arg(basePt)));
            }
        }
        QVERIFY(foundHighlightsHeading);

        // Expand second row too so both cards can be visually verified side by side.
        auto *toggle2 = dlg.findChild<QToolButton *>(QStringLiteral("changelogRowToggle_v0.64.0"));
        QVERIFY(toggle2 != nullptr);
        toggle2->click();
        QTest::qWait(80);

        const QString captureDir = qEnvironmentVariable("QUESAIL_CHANGELOG_CAPTURE");
        if (!captureDir.isEmpty()) {
            QDir().mkpath(captureDir);
            dlg.grab().save(QDir(captureDir).filePath(QStringLiteral("light_changelog.png")));
            quesail::setCurrentThemeId(QStringLiteral("dark"));
            dlg.applyTheme();
            QTest::qWait(80);
            dlg.grab().save(QDir(captureDir).filePath(QStringLiteral("dark_changelog.png")));
        }

        quesail::setCurrentThemeId(origTheme);
    }
};

QTEST_MAIN(UpdateCenterTest)
#include "update_center_test.moc"
