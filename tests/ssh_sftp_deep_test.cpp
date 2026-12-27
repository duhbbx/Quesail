// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../apps/desktop/sftp_enhanced_dialogs.hpp"
#include "../apps/desktop/ssh_terminal_extras.hpp"
#include "quesail/local_store.hpp"
#include "quesail/sftp_sync_ops.hpp"
#include "quesail/ui_theme.hpp"

#include <QBuffer>
#include <QCheckBox>
#include <QDir>
#include <QImage>
#include <QLineEdit>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>
#include <QTreeWidget>

using namespace quesail;
using namespace quesail::ui;

namespace {

SftpSyncAction findAction(const QVector<SftpSyncItem> &items, const QString &path) {
    for (const auto &it : items) {
        if (it.relativePath == path)
            return it.action;
    }
    return static_cast<SftpSyncAction>(-1);
}

bool containsPath(const QVector<SftpSyncItem> &items, const QString &path) {
    for (const auto &it : items) {
        if (it.relativePath == path)
            return true;
    }
    return false;
}

QByteArray makeTinyPng() {
    QImage img(4, 4, QImage::Format_RGBA8888);
    img.fill(Qt::blue);
    QByteArray out;
    QBuffer buf(&out);
    buf.open(QIODevice::WriteOnly);
    img.save(&buf, "PNG");
    return out;
}

} // namespace

class SshSftpDeepTest final : public QObject {
    Q_OBJECT

private slots:
    void syncDiffIncrementalMirrorAndExcludes() {
        const QVector<SftpSyncFileEntry> local{
            {QStringLiteral("same.txt"), 100, 1000, false},
            {QStringLiteral("updated.txt"), 250, 1200, false},
            {QStringLiteral("new_local.txt"), 50, 1300, false},
            {QStringLiteral("debug.log"), 999, 1400, false},
            {QStringLiteral(".git/HEAD"), 21, 1400, false},
            {QStringLiteral("sub/keep.conf"), 40, 1000, false},
        };
        const QVector<SftpSyncFileEntry> remote{
            {QStringLiteral("same.txt"), 100, 1001, false},
            {QStringLiteral("updated.txt"), 200, 1100, false},
            {QStringLiteral("only_remote.txt"), 80, 1050, false},
            {QStringLiteral("app.log"), 123, 1500, false},
            {QStringLiteral("sub/keep.conf"), 40, 1000, false},
        };
        const QStringList excludes = QStringList{QStringLiteral("*.log"), QStringLiteral(".git/**")};

        const auto inc = computeSftpSyncDiff(local, remote, SftpSyncDirection::LocalToRemote, false, excludes);
        QVERIFY(!containsPath(inc, QStringLiteral("debug.log")));
        QVERIFY(!containsPath(inc, QStringLiteral("app.log")));
        QVERIFY(!containsPath(inc, QStringLiteral(".git/HEAD")));
        QCOMPARE(findAction(inc, QStringLiteral("same.txt")), SftpSyncAction::Skip);
        QCOMPARE(findAction(inc, QStringLiteral("updated.txt")), SftpSyncAction::Upload);
        QCOMPARE(findAction(inc, QStringLiteral("new_local.txt")), SftpSyncAction::Upload);
        QCOMPARE(findAction(inc, QStringLiteral("only_remote.txt")), SftpSyncAction::Skip);

        const auto mirror = computeSftpSyncDiff(local, remote, SftpSyncDirection::LocalToRemote, true, excludes);
        QCOMPARE(findAction(mirror, QStringLiteral("only_remote.txt")), SftpSyncAction::DeleteRemote);

        const auto mirrorDown = computeSftpSyncDiff(local, remote, SftpSyncDirection::RemoteToLocal, true, excludes);
        QCOMPARE(findAction(mirrorDown, QStringLiteral("new_local.txt")), SftpSyncAction::DeleteLocal);
        QCOMPARE(findAction(mirrorDown, QStringLiteral("only_remote.txt")), SftpSyncAction::Download);

        const auto addOnly = computeSftpSyncDiff(local, remote, SftpSyncDirection::LocalToRemote, true, excludes, 2, true);
        QCOMPARE(findAction(addOnly, QStringLiteral("updated.txt")), SftpSyncAction::Skip);
        QCOMPARE(findAction(addOnly, QStringLiteral("new_local.txt")), SftpSyncAction::Upload);
        QCOMPARE(findAction(addOnly, QStringLiteral("only_remote.txt")), SftpSyncAction::Skip);

        const QVector<SftpSyncFileEntry> localBi{
            {QStringLiteral("newer_local.txt"), 10, 2000, false},
            {QStringLiteral("newer_remote.txt"), 10, 1000, false},
        };
        const QVector<SftpSyncFileEntry> remoteBi{
            {QStringLiteral("newer_local.txt"), 12, 1500, false},
            {QStringLiteral("newer_remote.txt"), 12, 1800, false},
        };
        const auto bi = computeSftpSyncDiff(localBi, remoteBi, SftpSyncDirection::Bidirectional, false, {});
        QCOMPARE(findAction(bi, QStringLiteral("newer_local.txt")), SftpSyncAction::Upload);
        QCOMPARE(findAction(bi, QStringLiteral("newer_remote.txt")), SftpSyncAction::Download);
    }

    void chmodOctalAndShellQuoting() {
        const SftpChmodSpec execSpec = buildOctalModeFromInt(0755);
        QCOMPARE(computeOctalMode(execSpec), QStringLiteral("0755"));
        QCOMPARE(computeOctalModeInt(execSpec), 0755);

        const SftpChmodSpec fileSpec = buildOctalModeFromInt(0644);
        QCOMPARE(computeOctalMode(fileSpec), QStringLiteral("0644"));

        SftpChmodSpec rec = execSpec;
        rec.recursive = true;
        rec.owner = QStringLiteral("www-data");
        rec.group = QStringLiteral("nginx");
        const QStringList paths = QStringList{
            QStringLiteral("/var/www/my app"),
            QStringLiteral("/tmp/it's $HOME; rm -rf /")
        };
        const QStringList cmds = buildChmodChownCommands(paths, rec);
        QCOMPARE(cmds.size(), 2);
        QCOMPARE(cmds.at(0), QStringLiteral("chmod -R 0755 '/var/www/my app' '/tmp/it'\\''s $HOME; rm -rf /'"));
        QCOMPARE(cmds.at(1), QStringLiteral("chown -R 'www-data:nginx' '/var/www/my app' '/tmp/it'\\''s $HOME; rm -rf /'"));

        SftpChmodSpec badOwner = fileSpec;
        badOwner.owner = QStringLiteral("root;id");
        const QStringList safeOnly = buildChmodChownCommands(QStringList{QStringLiteral("/tmp/a")}, badOwner);
        QCOMPARE(safeOnly.size(), 1);
        QVERIFY(safeOnly.at(0).startsWith(QStringLiteral("chmod 0644 ")));

        SftpChmodSpec groupOnly = fileSpec;
        groupOnly.group = QStringLiteral("staff");
        const QStringList groupCmds = buildChmodChownCommands(QStringList{QStringLiteral("/tmp/a")}, groupOnly);
        QCOMPARE(groupCmds.size(), 2);
        QCOMPARE(groupCmds.at(1), QStringLiteral("chown ':staff' '/tmp/a'"));
    }

    void linuxTelemetryParsing() {
        const QString probe1 = QStringLiteral(
            "===STAT===\n"
            "cpu  1000 100 300 8000 200 0 50 0 0 0\n"
            "===MEMINFO===\n"
            "MemTotal:        8192000 kB\n"
            "MemFree:         2048000 kB\n"
            "MemAvailable:    4096000 kB\n"
            "Buffers:          256000 kB\n"
            "Cached:          1024000 kB\n"
            "===DF===\n"
            "Filesystem     1024-blocks      Used Available Capacity Mounted on\n"
            "/dev/sda1        104857600  52428800  52428800      50% /\n"
            "===LOADAVG===\n"
            "0.42 0.38 0.31 1/240 12345\n"
            "===NETDEV===\n"
            "Inter-|   Receive |  Transmit\n"
            " face |bytes packets errs drop fifo frame compressed multicast|bytes packets errs drop fifo colls carrier compressed\n"
            "    lo: 99999 100 0 0 0 0 0 0 99999 100 0 0 0 0 0 0\n"
            "  eth0: 10000 50 0 0 0 0 0 0 20000 40 0 0 0 0 0 0\n");

        const ServerTelemetrySnapshot s1 = parseLinuxTelemetryOutput(probe1);
        QVERIFY(s1.valid);
        QVERIFY(s1.cpuPercent > 10.0 && s1.cpuPercent < 20.0);
        QVERIFY(qAbs(s1.memTotalMb - 8000.0) < 1.0);
        QVERIFY(qAbs(s1.memUsedMb - 4000.0) < 1.0);
        QVERIFY(qAbs(s1.diskTotalGb - 100.0) < 0.1);
        QVERIFY(qAbs(s1.diskUsedGb - 50.0) < 0.1);
        QCOMPARE(s1.load1, 0.42);
        QCOMPARE(s1.load5, 0.38);
        QCOMPARE(s1.rawRxBytes, quint64(10000));
        QCOMPARE(s1.rawTxBytes, quint64(20000));

        const QString probe2 = QStringLiteral(
            "===STAT===\n"
            "cpu  1400 100 400 8450 250 0 50 0 0 0\n"
            "===NETDEV===\n"
            "  eth0: 15000 60 0 0 0 0 0 0 22000 50 0 0 0 0 0 0\n");
        const ServerTelemetrySnapshot s2 = parseLinuxTelemetryOutput(probe2, &s1, 2.0);
        QVERIFY(s2.valid);
        QCOMPARE(qRound(s2.cpuPercent), 50);
        QCOMPARE(qRound(s2.rxBytesPerSec), 2500);
        QCOMPARE(qRound(s2.txBytesPerSec), 1000);

        const QString topLine = QStringLiteral("%Cpu(s): 12.5 us,  3.2 sy,  0.0 ni, 83.8 id,  0.5 wa");
        const ServerTelemetrySnapshot sTop = parseLinuxTelemetryOutput(topLine);
        QVERIFY(sTop.valid);
        QVERIFY(qAbs(sTop.cpuPercent - 16.2) < 0.1);

        const ServerTelemetrySnapshot empty = parseLinuxTelemetryOutput(QStringLiteral("garbage"));
        QVERIFY(!empty.valid);
    }

    void snippetAndBookmarkStorePersistence() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = QDir(dir.path()).filePath(QStringLiteral("state.sqlite"));

        SshSnippetStore snippetStore(dbPath);
        SshSnippetEntry e1;
        e1.id = QStringLiteral("sn-1");
        e1.title = QStringLiteral("Check ports");
        e1.group = QStringLiteral("Network");
        e1.command = QStringLiteral("ss -tulpn");
        e1.description = QStringLiteral("List listening sockets");
        snippetStore.upsert(e1);

        SshSnippetEntry e2;
        e2.id = QStringLiteral("sn-2");
        e2.title = QStringLiteral("Disk usage");
        e2.group = QStringLiteral("System");
        e2.command = QStringLiteral("df -h");
        snippetStore.upsert(e2);

        const auto loadedSnippets = snippetStore.load();
        QCOMPARE(loadedSnippets.size(), 2);
        e1.command = QStringLiteral("ss -lntup");
        snippetStore.upsert(e1);
        const auto afterUpdate = snippetStore.load();
        QCOMPARE(afterUpdate.size(), 2);
        QCOMPARE(afterUpdate.at(0).command, QStringLiteral("ss -lntup"));
        QCOMPARE(snippetStore.remove(QStringLiteral("sn-2")).size(), 1);

        SftpBookmarkStore bmStore(dbPath);
        bmStore.addBookmark({QStringLiteral("prof-a"), QStringLiteral("/var/log"), QStringLiteral("Logs")});
        bmStore.addBookmark({QStringLiteral("prof-b"), QStringLiteral("/etc/nginx"), QStringLiteral("Nginx")});
        QCOMPARE(bmStore.load(QStringLiteral("prof-a")).size(), 1);
        QCOMPARE(bmStore.load(QStringLiteral("prof-b")).size(), 1);
        QCOMPARE(bmStore.load().size(), 2);
        QCOMPARE(bmStore.removeBookmark(QStringLiteral("prof-a"), QStringLiteral("/var/log")).size(), 0);
        QCOMPARE(bmStore.load(QStringLiteral("prof-b")).size(), 1);
    }

    void previewKindAndHexDump() {
        QCOMPARE(detectSftpPreviewKind(QStringLiteral("notes.txt"), QByteArray("hello")), SftpPreviewKind::Text);
        QCOMPARE(detectSftpPreviewKind(QStringLiteral("cfg"), QByteArray("{\"a\":1}")), SftpPreviewKind::Json);
        QCOMPARE(detectSftpPreviewKind(QStringLiteral("README.md"), QByteArray("# Hi")), SftpPreviewKind::Markdown);
        QCOMPARE(detectSftpPreviewKind(QStringLiteral("img.bin"), makeTinyPng()), SftpPreviewKind::Image);
        QCOMPARE(detectSftpPreviewKind(QStringLiteral("data.bin"), QByteArray("AB\0CD", 5)), SftpPreviewKind::Binary);

        bool truncated = false;
        const QString hex = formatSftpHexDump(QByteArray("0123456789ABCDEF!"), 16, &truncated);
        QVERIFY(truncated);
        QVERIFY(hex.contains(QStringLiteral("00000000")));
        QVERIFY(hex.contains(QStringLiteral("|0123456789ABCDEF|")));
    }

    void uiSmokeDialogsAndExtras() {
        // SftpChmodDialog
        SftpChmodDialog chmodDlg(QStringList{QStringLiteral("/var/www/site")}, 0644, QString(), QString());
        QCOMPARE(chmodDlg.octalMode(), QStringLiteral("0644"));
        chmodDlg.setRecursive(true);
        chmodDlg.setOwnerGroup(QStringLiteral("deploy"), QStringLiteral("www"));
        auto *execOwner = chmodDlg.findChild<QCheckBox *>(QStringLiteral("sftpChmod_0_2"));
        QVERIFY(execOwner != nullptr);
        execOwner->setChecked(true);
        QCOMPARE(chmodDlg.octalMode(), QStringLiteral("0744"));
        const QStringList cmds = chmodDlg.generatedCommands();
        QCOMPARE(cmds.size(), 2);
        QVERIFY(cmds.at(0).contains(QStringLiteral("chmod -R 0744")));
        QVERIFY(cmds.at(1).contains(QStringLiteral("chown -R 'deploy:www'")));

        // SftpPreviewDialog: JSON
        QByteArray savedPayload;
        SftpPreviewDialog jsonDlg(QStringLiteral("/etc/app.json"), QByteArray("{\"k\":1}"),
                                  [&](const QByteArray &b) { savedPayload = b; });
        QCOMPARE(jsonDlg.previewKind(), SftpPreviewKind::Json);
        QVERIFY(jsonDlg.displayedText().contains(QLatin1Char('\n')));
        auto *saveBtn = jsonDlg.findChild<QToolButton *>(QStringLiteral("sftpPreviewSave"));
        QVERIFY(saveBtn != nullptr);
        saveBtn->click();
        QVERIFY(savedPayload.contains("\"k\""));

        // SftpPreviewDialog: Markdown toggle
        SftpPreviewDialog mdDlg(QStringLiteral("/docs/README.md"), QByteArray("# Title\n\nBody"));
        QCOMPARE(mdDlg.previewKind(), SftpPreviewKind::Markdown);
        QVERIFY(!mdDlg.isMarkdownSourceMode());
        mdDlg.toggleMarkdownMode();
        QVERIFY(mdDlg.isMarkdownSourceMode());
        QVERIFY(mdDlg.displayedText().contains(QStringLiteral("# Title")));

        // SftpPreviewDialog: PNG image
        SftpPreviewDialog imgDlg(QStringLiteral("/tmp/pic.png"), makeTinyPng());
        QCOMPARE(imgDlg.previewKind(), SftpPreviewKind::Image);

        // SftpPreviewDialog: Binary hex dump
        SftpPreviewDialog binDlg(QStringLiteral("/tmp/raw.bin"), QByteArray("\x00\x01\x02XYZ", 6));
        QCOMPARE(binDlg.previewKind(), SftpPreviewKind::Binary);
        QVERIFY(binDlg.displayedText().contains(QStringLiteral("00000000")));

        // SftpSyncDialog
        bool executed = false;
        int executedCount = 0;
        SftpSyncDialog syncDlg(
            QStringLiteral("/local"), QStringLiteral("/remote"),
            {{QStringLiteral("a.txt"), 10, 100, false}, {QStringLiteral("skip.log"), 5, 100, false}},
            {{QStringLiteral("b.txt"), 20, 100, false}},
            [&](const QVector<SftpSyncItem> &items, SftpSyncDirection) {
                executed = true;
                executedCount = int(items.size());
            });
        QVERIFY(syncDlg.allItems().size() >= 1);
        auto *execBtn = syncDlg.findChild<QToolButton *>(QStringLiteral("sftpSyncExecute"));
        QVERIFY(execBtn != nullptr && execBtn->isEnabled());
        execBtn->click();
        QVERIFY(executed);
        QVERIFY(executedCount >= 1);

        // SftpBookmarksRateBar
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = QDir(dir.path()).filePath(QStringLiteral("ui.sqlite"));
        SftpBookmarksRateBar bmBar;
        bmBar.setStoreContext(dbPath, QStringLiteral("p1"));
        QSignalSpy rateSpy(&bmBar, &SftpBookmarksRateBar::rateLimitChanged);
        QSignalSpy jumpSpy(&bmBar, &SftpBookmarksRateBar::bookmarkJumpRequested);
        QVERIFY(bmBar.addCurrentBookmark(QStringLiteral("/srv/app"), QStringLiteral("App")));
        QCOMPARE(bmBar.bookmarks().size(), 1);
        auto *jumpBtn = bmBar.findChild<QToolButton *>(QStringLiteral("sftpBookmarkJump"));
        QVERIFY(jumpBtn != nullptr);
        jumpBtn->click();
        QCOMPARE(jumpSpy.count(), 1);
        QCOMPARE(jumpSpy.at(0).at(0).toString(), QStringLiteral("/srv/app"));
        QVERIFY(bmBar.removeBookmarkAt(0));
        QCOMPARE(bmBar.bookmarks().size(), 0);
        QVERIFY(rateSpy.count() >= 0);

        // SshBroadcastBar
        SshBroadcastBar bcBar;
        bcBar.setSessions({{QStringLiteral("1"), QStringLiteral("web-1")},
                           {QStringLiteral("2"), QStringLiteral("web-2")}});
        bcBar.setHasProductionTarget(true);
        QCOMPARE(bcBar.selectedTargetIds().size(), 2);
        QSignalSpy bcSpy(&bcBar, &SshBroadcastBar::broadcastCommandRequested);
        bcBar.triggerBroadcast(QStringLiteral("uptime"));
        QCOMPARE(bcSpy.count(), 1);
        QCOMPARE(bcSpy.at(0).at(0).toString(), QStringLiteral("uptime"));
        QCOMPARE(bcSpy.at(0).at(1).toStringList().size(), 2);

        // SshSnippetsDrawer
        SshSnippetsDrawer drawer;
        drawer.setStorePath(dbPath);
        SshSnippetEntry s1{QStringLiteral("id1"), QStringLiteral("Nginx reload"), QStringLiteral("Web"),
                           QStringLiteral("sudo nginx -s reload"), QStringLiteral("Reload config")};
        drawer.upsertSnippet(s1);
        QCOMPARE(drawer.visibleSnippetCount(), 1);
        drawer.setFilterText(QStringLiteral("nonexistent"));
        QCOMPARE(drawer.visibleSnippetCount(), 0);
        drawer.setFilterText(QStringLiteral("nginx"));
        QCOMPARE(drawer.visibleSnippetCount(), 1);
        drawer.deleteSnippetById(QStringLiteral("id1"));
        QCOMPARE(drawer.visibleSnippetCount(), 0);

        // SshTelemetryStatusBar + 4-theme refresh check
        SshTelemetryStatusBar bar;
        ServerTelemetrySnapshot high;
        high.valid = true;
        high.cpuPercent = 92.3;
        high.memUsedMb = 7200.0;
        high.memTotalMb = 8000.0;
        high.diskUsedGb = 90.0;
        high.diskTotalGb = 100.0;
        high.load1 = 3.5;
        high.load5 = 2.8;
        high.rxBytesPerSec = 2048.0;
        high.txBytesPerSec = 1024.0;
        bar.updateSnapshot(high);
        QVERIFY(bar.isCpuHigh());
        QVERIFY(bar.isMemHigh());
        QVERIFY(bar.isDiskHigh());
        QVERIFY(bar.cpuText().contains(QStringLiteral("92.3")));
        for (const QString &tid : builtinThemeIds()) {
            quesail::setCurrentThemeId(tid);
            notifyThemeRefreshes();
        }
        bar.clear();
        QVERIFY(!bar.isCpuHigh());
    }
};

QTEST_MAIN(SshSftpDeepTest)
#include "ssh_sftp_deep_test.moc"
