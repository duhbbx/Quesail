#include "update_dialog.hpp"
#include "quesail/auto_updater.hpp"

#include <QApplication>
#include <QFrame>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QTextBrowser>
#include <QToolButton>
#include <QtTest>

class UpdateDialogTest : public QObject {
    Q_OBJECT

private slots:
    void defaultLayoutAndSafetyBanner() {
        UpdateDialog cleanDialog(QStringLiteral("0.62.0-dev"), 0, 0);
        cleanDialog.resize(740, 560);
        cleanDialog.show();
        QTest::qWait(20);

        auto *advPanel = cleanDialog.findChild<QFrame *>(QStringLiteral("updateAdvancedPanel"));
        auto *downloadBtn = cleanDialog.findChild<QPushButton *>(QStringLiteral("downloadUpdateButton"));
        auto *openInstallerBtn = cleanDialog.findChild<QPushButton *>(QStringLiteral("openInstallerButton"));
        auto *warningBanner = cleanDialog.findChild<QFrame *>(QStringLiteral("updateSafetyWarningBanner"));
        auto *safetyBadge = cleanDialog.findChild<QLabel *>(QStringLiteral("updateSafetyBadge"));

        QVERIFY(advPanel != nullptr);
        QVERIFY(downloadBtn != nullptr);
        QVERIFY(openInstallerBtn != nullptr);
        QVERIFY(warningBanner != nullptr);
        QVERIFY(safetyBadge != nullptr);

        QVERIFY(advPanel->isHidden());
        QVERIFY(!downloadBtn->isEnabled());
        QVERIFY(!openInstallerBtn->isEnabled());
        QVERIFY(warningBanner->isHidden());
        QCOMPARE(safetyBadge->property("badgeKind").toString(), QStringLiteral("success"));

        auto assertToggleFullyVisible = [&](UpdateDialog &dlg, const char *label) {
            auto *btn = dlg.findChild<QPushButton *>(QStringLiteral("toggleAdvancedUpdateButton"));
            QVERIFY2(btn != nullptr, label);
            const QRect mapped(btn->mapTo(&dlg, QPoint(0, 0)), btn->size());
            QVERIFY2(mapped.top() >= 0 && mapped.bottom() <= dlg.height(),
                     qPrintable(QStringLiteral("%1 toggleBtn clipped vertically: top=%2 bottom=%3 dlgH=%4")
                                    .arg(QString::fromLatin1(label)).arg(mapped.top()).arg(mapped.bottom()).arg(dlg.height())));
            QVERIFY2(btn->height() >= btn->sizeHint().height(),
                     qPrintable(QStringLiteral("%1 toggleBtn crushed: h=%2 hint=%3")
                                    .arg(QString::fromLatin1(label)).arg(btn->height()).arg(btn->sizeHint().height())));
        };
        auto *cleanScroll = cleanDialog.findChild<QScrollArea *>(QStringLiteral("updateDialogScrollArea"));
        QVERIFY(cleanScroll != nullptr);
        QCOMPARE(cleanScroll->verticalScrollBar()->maximum(), 0);
        assertToggleFullyVisible(cleanDialog, "clean 740x560");

        cleanDialog.resize(680, 500);
        QTest::qWait(20);
        QApplication::processEvents();
        assertToggleFullyVisible(cleanDialog, "clean 680x500");

        UpdateDialog dirtyDialog(QStringLiteral("0.62.0-dev"), 2, 1);
        dirtyDialog.resize(740, 560);
        dirtyDialog.show();
        QTest::qWait(20);

        auto *dirtyBanner = dirtyDialog.findChild<QFrame *>(QStringLiteral("updateSafetyWarningBanner"));
        auto *dirtyBadge = dirtyDialog.findChild<QLabel *>(QStringLiteral("updateSafetyBadge"));
        QVERIFY(dirtyBanner != nullptr);
        QVERIFY(dirtyBadge != nullptr);
        QVERIFY(!dirtyBanner->isHidden());
        QCOMPARE(dirtyBadge->property("badgeKind").toString(), QStringLiteral("danger"));
        assertToggleFullyVisible(dirtyDialog, "dirty 740x560");
    }

    void advancedPanelExpandsWithoutClippingOrCollapse() {
        UpdateDialog dialog(QStringLiteral("0.62.0-dev"), 0, 0);
        dialog.resize(740, 560);
        dialog.show();
        QTest::qWait(20);

        auto *toggleBtn = dialog.findChild<QPushButton *>(QStringLiteral("toggleAdvancedUpdateButton"));
        auto *advPanel = dialog.findChild<QFrame *>(QStringLiteral("updateAdvancedPanel"));
        auto *notesView = dialog.findChild<QTextBrowser *>(QStringLiteral("updateReleaseNotesView"));
        auto *downloadBtn = dialog.findChild<QPushButton *>(QStringLiteral("downloadUpdateButton"));
        auto *manifestInput = dialog.findChild<QLineEdit *>(QStringLiteral("updateManifestUrlInput"));
        auto *shaInput = dialog.findChild<QLineEdit *>(QStringLiteral("updateExpectedSha256Input"));
        auto *sigInput = dialog.findChild<QLineEdit *>(QStringLiteral("updateExpectedSignatureInput"));
        auto *pkgInput = dialog.findChild<QLineEdit *>(QStringLiteral("updatePackagePathInput"));
        auto *verifyBtn = dialog.findChild<QPushButton *>(QStringLiteral("verifyUpdatePackageButton"));
        auto *verifyBadge = dialog.findChild<QLabel *>(QStringLiteral("updateVerificationBadge"));
        auto *planView = dialog.findChild<QPlainTextEdit *>(QStringLiteral("updateInstallPlanView"));

        QVERIFY(toggleBtn && advPanel && notesView && downloadBtn &&
                manifestInput && shaInput && sigInput && pkgInput &&
                verifyBtn && verifyBadge && planView);
        QVERIFY(advPanel->isHidden());

        toggleBtn->click();
        QTest::qWait(30);
        QApplication::processEvents();

        auto assertNoVerticalOverlap = [&]() {
            QVERIFY2(notesView->geometry().bottom() < downloadBtn->geometry().top(),
                     qPrintable(QStringLiteral("notesView overlaps downloadBtn: %1 vs %2")
                                    .arg(notesView->geometry().bottom())
                                    .arg(downloadBtn->geometry().top())));
            QVERIFY2(manifestInput->geometry().bottom() < shaInput->geometry().top(),
                     qPrintable(QStringLiteral("manifestInput overlaps shaInput: %1 vs %2")
                                    .arg(manifestInput->geometry().bottom())
                                    .arg(shaInput->geometry().top())));
            QVERIFY2(shaInput->geometry().bottom() < sigInput->geometry().top(),
                     qPrintable(QStringLiteral("shaInput overlaps sigInput: %1 vs %2")
                                    .arg(shaInput->geometry().bottom())
                                    .arg(sigInput->geometry().top())));
            QVERIFY2(sigInput->geometry().bottom() < pkgInput->geometry().top(),
                     qPrintable(QStringLiteral("sigInput overlaps pkgInput: %1 vs %2")
                                    .arg(sigInput->geometry().bottom())
                                    .arg(pkgInput->geometry().top())));
            QVERIFY2(pkgInput->geometry().bottom() < verifyBadge->geometry().top(),
                     qPrintable(QStringLiteral("pkgInput overlaps verifyBadge: %1 vs %2")
                                    .arg(pkgInput->geometry().bottom())
                                    .arg(verifyBadge->geometry().top())));
            QVERIFY2(verifyBadge->geometry().bottom() < planView->geometry().top(),
                     qPrintable(QStringLiteral("verifyBadge overlaps planView: %1 vs %2")
                                    .arg(verifyBadge->geometry().bottom())
                                    .arg(planView->geometry().top())));
            QVERIFY2(planView->height() >= 70,
                     qPrintable(QStringLiteral("planView crushed: height=%1").arg(planView->height())));
        };

        QVERIFY(!advPanel->isHidden());
        QVERIFY2(manifestInput->width() >= 200,
                 qPrintable(QStringLiteral("manifestInput width too narrow: %1").arg(manifestInput->width())));
        QVERIFY2(shaInput->width() >= 200,
                 qPrintable(QStringLiteral("shaInput width too narrow: %1").arg(shaInput->width())));
        QVERIFY2(pkgInput->width() >= 200,
                 qPrintable(QStringLiteral("pkgInput width too narrow: %1").arg(pkgInput->width())));
        QVERIFY2(verifyBtn->height() >= verifyBtn->sizeHint().height(),
                 qPrintable(QStringLiteral("verifyBtn clipped: height=%1 sizeHint=%2")
                                .arg(verifyBtn->height())
                                .arg(verifyBtn->sizeHint().height())));
        assertNoVerticalOverlap();

        // Shrinking the dialog while expanded must still keep zero overlap via QScrollArea.
        dialog.resize(740, 520);
        QTest::qWait(30);
        QApplication::processEvents();
        assertNoVerticalOverlap();
    }

    void manifestLoadPopulatesNotesAndEnablesDownload() {
        UpdateDialog dialog(QStringLiteral("0.61.0"), 0, 0);
        dialog.resize(740, 560);
        dialog.show();
        QTest::qWait(20);

        const QString expectedSha = QString(64, QLatin1Char('a'));
        QJsonObject artifact;
        artifact.insert(QStringLiteral("platform"), quesail::currentUpdatePlatform());
        artifact.insert(QStringLiteral("arch"), quesail::currentUpdateArch());
        artifact.insert(QStringLiteral("format"), QStringLiteral("dmg"));
        artifact.insert(QStringLiteral("downloadUrl"),
                        QStringLiteral("https://example.com/Quesail-0.63.0.dmg"));
        artifact.insert(QStringLiteral("sha256Hex"), expectedSha);
        artifact.insert(QStringLiteral("byteSize"), 44040192);

        QJsonObject manifest;
        manifest.insert(QStringLiteral("version"), QStringLiteral("0.63.0"));
        manifest.insert(QStringLiteral("channel"), QStringLiteral("stable"));
        manifest.insert(QStringLiteral("publishedAtIso"), QStringLiteral("2026-12-19T00:00:00Z"));
        manifest.insert(QStringLiteral("releaseNotes"), QStringLiteral("### New\n- Improved updater dialog"));
        manifest.insert(QStringLiteral("artifacts"), QJsonArray{artifact});

        dialog.loadManifestBytes(QJsonDocument(manifest).toJson(QJsonDocument::Compact),
                                 QStringLiteral("fixture.json"));
        QApplication::processEvents();

        auto *statusBadge = dialog.findChild<QLabel *>(QStringLiteral("updateCheckStatusBadge"));
        auto *notesView = dialog.findChild<QTextBrowser *>(QStringLiteral("updateReleaseNotesView"));
        auto *downloadBtn = dialog.findChild<QPushButton *>(QStringLiteral("downloadUpdateButton"));
        auto *shaInput = dialog.findChild<QLineEdit *>(QStringLiteral("updateExpectedSha256Input"));
        auto *artifactInfo = dialog.findChild<QLabel *>(QStringLiteral("updateArtifactInfo"));

        QVERIFY(statusBadge && notesView && downloadBtn && shaInput && artifactInfo);
        QVERIFY(dialog.lastCheckResult().hasUpdate);
        QCOMPARE(statusBadge->property("badgeKind").toString(), QStringLiteral("warning"));
        QVERIFY(statusBadge->text().contains(QStringLiteral("0.63.0")));
        QVERIFY(notesView->toPlainText().contains(QStringLiteral("Improved updater dialog")));
        QVERIFY(downloadBtn->isEnabled());
        QCOMPARE(shaInput->text(), expectedSha);
        QVERIFY(artifactInfo->text().contains(QStringLiteral("DMG")));
    }

    void releaseNotesDisableHtmlSwallowingAndToggleFullDetails() {
        UpdateDialog dialog(QStringLiteral("0.62.0"), 0, 0);
        dialog.resize(740, 560);
        dialog.show();
        QTest::qWait(20);

        const QString notes = QStringLiteral(
            "# Quesail 0.62.0\n\n"
            "> **Stable Release / 正式版**\n\n"
            "## 重点更新 / Highlights\n\n"
            "- **核心修复**: 优化发布说明渲染与对比度。\n\n"
            "## 问题修复 / Bug Fixes\n\n"
            "- **core,desktop**: fix Qt 5.15 QVector<QVariant> row type and explicit includes for PCH=OFF builds (`26043a2fb`)\n"
            "- **ci,core,desktop**: fix Qt 5.15 QStringList assign, MSVC QLabel include, and CodeQL build speed (`a07639837`)\n"
            "- **sql**: include <stdexcept> in plan_sql.cpp for GCC builds (`da8c774e5`)\n");

        QJsonObject manifest;
        manifest.insert(QStringLiteral("version"), QStringLiteral("0.62.0"));
        manifest.insert(QStringLiteral("channel"), QStringLiteral("stable"));
        manifest.insert(QStringLiteral("publishedAtIso"), QStringLiteral("2026-12-20T00:00:00Z"));
        manifest.insert(QStringLiteral("releaseNotes"), notes);
        manifest.insert(QStringLiteral("artifacts"), QJsonArray{});

        dialog.loadManifestBytes(QJsonDocument(manifest).toJson(QJsonDocument::Compact),
                                 QStringLiteral("release-0.62.0.json"));
        QApplication::processEvents();

        auto *toggleBtn = dialog.findChild<QToolButton *>(QStringLiteral("updateToggleFullNotes"));
        auto *notesView = dialog.findChild<QTextBrowser *>(QStringLiteral("updateReleaseNotesView"));
        QVERIFY(toggleBtn && notesView);
        QVERIFY(!toggleBtn->isHidden());

        // Collapsed by default: shows Highlights only.
        const QString summaryText = notesView->toPlainText();
        QVERIFY(summaryText.contains(QStringLiteral("优化发布说明渲染与对比度")));
        QVERIFY(!summaryText.contains(QStringLiteral("a07639837")));

        // Expanded: shows angle brackets literally without swallowing following text.
        toggleBtn->click();
        QApplication::processEvents();
        const QString fullText = notesView->toPlainText();
        QVERIFY2(fullText.contains(QStringLiteral("QVector<QVariant> row type")), qPrintable(fullText));
        QVERIFY2(fullText.contains(QStringLiteral("fix Qt 5.15 QStringList assign")), qPrintable(fullText));
        QVERIFY2(fullText.contains(QStringLiteral("include <stdexcept> in plan_sql.cpp")), qPrintable(fullText));
        QVERIFY(!fullText.contains(QStringLiteral("QVector26043a2fb")));

        // Clicking again collapses back to Highlights.
        toggleBtn->click();
        QApplication::processEvents();
        QVERIFY(!notesView->toPlainText().contains(QStringLiteral("a07639837")));
    }
};

QTEST_MAIN(UpdateDialogTest)
#include "update_dialog_test.moc"
