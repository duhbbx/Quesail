// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor.hpp"
#include "editor_git_gutter.hpp"
#include "git_repo_registry.hpp"
#include "navigation_pane.hpp"
#include "popup_surface.hpp"
#include "quesail/git_diff_engine.hpp"
#include "quesail/git_workspace.hpp"
#include "script_repo_sidebar.hpp"
#include "sql_diff_view.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QLabel>
#include <QProcess>
#include <QStyle>
#include <QTemporaryDir>
#include <QToolButton>
#include <QTreeWidget>
#include <QtTest>

using namespace quesail;

namespace {

bool writeUtf8File(const QString &path, const QString &text) {
    QFileInfo fi(path);
    if (!QDir().mkpath(fi.absolutePath()))
        return false;
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    const QByteArray bytes = text.toUtf8();
    return f.write(bytes) == bytes.size();
}

QString readUtf8File(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return QString::fromUtf8(f.readAll());
}

bool runLocalGit(const QString &dir, const QStringList &args) {
    QProcess p;
    p.setWorkingDirectory(dir);
    p.start(QStringLiteral("git"), args);
    return p.waitForFinished(10000) && p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
}

bool initTempRepo(const QString &dir) {
    const auto res = initGitRepository(dir, true);
    if (!res.ok)
        return false;
    return runLocalGit(dir, QStringList{QStringLiteral("config"), QStringLiteral("user.name"), QStringLiteral("Quesail Test")}) &&
           runLocalGit(dir, QStringList{QStringLiteral("config"), QStringLiteral("user.email"), QStringLiteral("test@example.com")});
}

} // namespace

class GitVersioningTest final : public QObject {
    Q_OBJECT

private slots:
    void fullLifecycleBranchesHistoryStashBlame() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString repo = tmp.path();
        QVERIFY(initTempRepo(repo));
        QVERIFY(QFileInfo::exists(QDir(repo).filePath(QStringLiteral(".gitignore"))));
        QCOMPARE(findGitRepoRoot(repo), QDir::cleanPath(QFileInfo(repo).canonicalFilePath()));

        const QString sqlFile = QDir(repo).filePath(QStringLiteral("mysql/users.sql"));
        QVERIFY(writeUtf8File(sqlFile, QStringLiteral("SELECT id\nFROM users\nWHERE active = 1;\n")));

        // Stage & commit v1 (include .gitignore so working tree is clean)
        QVERIFY(stageGitFiles(repo, QStringList{QStringLiteral(".gitignore"), QStringLiteral("mysql/users.sql")}).ok);
        QVERIFY(commitGitChanges(repo, QStringLiteral("feat: initial users query")).ok);

        const auto sumClean = inspectGitWorkspace(repo);
        QVERIFY(sumClean.isGitRepo);
        QVERIFY(sumClean.files.isEmpty());

        // Modify -> unstage/stage -> commit v2 -> amend
        QVERIFY(writeUtf8File(sqlFile, QStringLiteral("SELECT id, name\nFROM users\nWHERE active = 1;\n")));
        const auto sumDirty = inspectGitWorkspace(repo);
        QCOMPARE(sumDirty.files.size(), 1);
        QVERIFY(sumDirty.files.first().unstaged);
        QVERIFY(sumDirty.files.first().isSql);

        QVERIFY(stageGitFiles(repo, QStringList{QStringLiteral("mysql/users.sql")}).ok);
        QVERIFY(unstageGitFiles(repo, QStringList{QStringLiteral("mysql/users.sql")}).ok);
        const auto sumAfterUnstage = inspectGitWorkspace(repo);
        QVERIFY(sumAfterUnstage.files.first().unstaged);
        QVERIFY(!sumAfterUnstage.files.first().staged);

        QVERIFY(stageGitFiles(repo, QStringList{QStringLiteral("mysql/users.sql")}).ok);
        QVERIFY(commitGitChanges(repo, QStringLiteral("feat: add name")).ok);
        QVERIFY(commitGitChanges(repo, QStringLiteral("feat: add name column"), true).ok);

        const auto history = listGitHistory(repo, {}, 10);
        QCOMPARE(history.size(), 2);
        QCOMPARE(history.first().subject, QStringLiteral("feat: add name column"));

        const auto filesInHead = listGitCommitFiles(repo, history.first().hash);
        QCOMPARE(filesInHead.size(), 1);
        QCOMPARE(filesInHead.first().path, QStringLiteral("mysql/users.sql"));
        QVERIFY(readGitCommitFileDiff(repo, history.first().hash, QStringLiteral("mysql/users.sql")).contains(QStringLiteral("+SELECT id, name")));

        const QString v1Text = readGitFileAtRevision(repo, QStringLiteral("mysql/users.sql"), history.last().hash);
        QVERIFY(v1Text.contains(QStringLiteral("SELECT id\n")));

        // Blame
        const auto blame = readGitFileBlame(repo, QStringLiteral("mysql/users.sql"));
        QCOMPARE(blame.size(), 3);
        QCOMPARE(blame.first().author, QStringLiteral("Quesail Test"));

        // Branch lifecycle
        QVERIFY(createGitBranch(repo, QStringLiteral("feat/sql-branch"), {}, true).ok);
        const auto branches = listGitBranches(repo);
        bool sawFeat = false;
        QString defaultBranch;
        for (const auto &b : branches) {
            if (b.name == QStringLiteral("feat/sql-branch") && b.isCurrent)
                sawFeat = true;
            else if (!b.isRemote)
                defaultBranch = b.name;
        }
        QVERIFY(sawFeat);
        QVERIFY(!defaultBranch.isEmpty());

        // Stash push / list / pop
        QVERIFY(writeUtf8File(sqlFile, QStringLiteral("SELECT id, name, email\nFROM users\nWHERE active = 1;\n")));
        QVERIFY(pushGitStash(repo, QStringLiteral("wip email"), true).ok);
        const auto stashes = listGitStashes(repo);
        QCOMPARE(stashes.size(), 1);
        QVERIFY(inspectGitWorkspace(repo).files.isEmpty());
        QVERIFY(applyOrPopGitStash(repo, stashes.first().ref, true).ok);
        QVERIFY(readUtf8File(sqlFile).contains(QStringLiteral("email")));

        // Discard changes
        QVERIFY(discardGitFileChanges(repo, QStringList{QStringLiteral("mysql/users.sql")}, false).ok);
        QVERIFY(!readUtf8File(sqlFile).contains(QStringLiteral("email")));

        // Restore older revision
        QVERIFY(restoreGitFileFromRevision(repo, QStringLiteral("mysql/users.sql"), history.last().hash).ok);
        QVERIFY(!readUtf8File(sqlFile).contains(QStringLiteral("name")));
        QVERIFY(discardGitFileChanges(repo, QStringList{QStringLiteral("mysql/users.sql")}, false).ok);

        // Switch back & delete branch
        QVERIFY(checkoutGitBranch(repo, defaultBranch).ok);
        QVERIFY(deleteGitBranch(repo, QStringLiteral("feat/sql-branch"), true).ok);

        // Repository tree listing
        const auto treeEntries = listGitRepositoryFiles(repo, true, {});
        bool sawUsersSql = false;
        for (const auto &e : treeEntries) {
            if (!e.isDir && e.relativePath == QStringLiteral("mysql/users.sql"))
                sawUsersSql = true;
        }
        QVERIFY(sawUsersSql);

        // Rename tracking with --follow
        const QString renamedFile = QDir(repo).filePath(QStringLiteral("mysql/users_v2.sql"));
        QVERIFY(runLocalGit(repo, QStringList{QStringLiteral("mv"), QStringLiteral("mysql/users.sql"), QStringLiteral("mysql/users_v2.sql")}));
        QVERIFY(commitGitChanges(repo, QStringLiteral("chore: rename users sql")).ok);
        const auto followLog = listGitFileHistory(repo, QStringLiteral("mysql/users_v2.sql"), 20);
        QVERIFY(followLog.size() >= 3);
        Q_UNUSED(renamedFile);
    }

    void diffHunkPatchPartialStageAndRevert() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString repo = tmp.path();
        QVERIFY(initTempRepo(repo));

        const QString rel = QStringLiteral("report.sql");
        const QString path = QDir(repo).filePath(rel);
        const QString base = QStringLiteral("line1\nline2\nline3\nline4\nline5\nline6\nline7\n");
        const QString edited = QStringLiteral("line1_mod\nline2\nline3\nline4\nline5\nline6\nline7_mod\n");
        QVERIFY(writeUtf8File(path, base));
        QVERIFY(stageGitFiles(repo, QStringList{rel}).ok);
        QVERIFY(commitGitChanges(repo, QStringLiteral("base")).ok);

        QVERIFY(writeUtf8File(path, edited));
        const auto diff = computeTextLineDiff(base, edited, false);
        QCOMPARE(diff.hunks.size(), 2);

        // Partial stage ONLY hunk 0
        const QString patch0 = buildHunkUnifiedPatch(rel, diff.hunks.first());
        const auto stageRes = stageGitHunkPatch(repo, patch0, false);
        QVERIFY2(stageRes.ok, qPrintable(stageRes.error));

        const QString stagedContent = readGitFileAtRevision(repo, rel, QStringLiteral(":0"));
        QVERIFY(stagedContent.contains(QStringLiteral("line1_mod")));
        QVERIFY(!stagedContent.contains(QStringLiteral("line7_mod")));

        // Reverse-unstage hunk 0
        const auto unstageRes = stageGitHunkPatch(repo, patch0, true);
        QVERIFY2(unstageRes.ok, qPrintable(unstageRes.error));
        const QString afterUnstage = readGitFileAtRevision(repo, rel, QStringLiteral(":0"));
        QVERIFY(!afterUnstage.contains(QStringLiteral("line1_mod")));

        // Revert hunk 1 in text only
        const QString reverted = revertHunkInText(edited, diff.hunks.at(1));
        QVERIFY(reverted.contains(QStringLiteral("line1_mod")));
        QVERIFY(reverted.contains(QStringLiteral("line7\n")));
        QVERIFY(!reverted.contains(QStringLiteral("line7_mod")));
    }

    void commitSafetyAndGitignoreAndScriptRules() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString repo = tmp.path();
        QVERIFY(initTempRepo(repo));

        QVERIFY(writeUtf8File(QDir(repo).filePath(QStringLiteral(".env")), QStringLiteral("FOO=bar\n")));
        const auto warnings = checkGitCommitSafety(repo, QStringList{QStringLiteral(".env")});
        QVERIFY(!warnings.isEmpty());

        QVERIFY(appendGitignorePattern(repo, QStringLiteral("secrets/*.sql")).ok);
        QVERIFY(readUtf8File(QDir(repo).filePath(QStringLiteral(".gitignore"))).contains(QStringLiteral("secrets/*.sql")));

        GitRepoScriptConfig cfg;
        cfg.defaultDialectKey = databaseKindKey(DatabaseKind::PostgreSQL);
        cfg.rules.append(GitScriptDialectRule{QStringLiteral("mysql/**"), databaseKindKey(DatabaseKind::MySQL), QStringLiteral("shop"), QString()});
        cfg.rules.append(GitScriptDialectRule{QStringLiteral("dm/*.sql"), databaseKindKey(DatabaseKind::Dameng), QString(), QStringLiteral("TEST")});
        QString err;
        QVERIFY2(saveGitRepoScriptConfig(repo, cfg, &err), qPrintable(err));

        const auto loaded = loadGitRepoScriptConfig(repo);
        const auto m1 = matchGitScriptRule(loaded, QStringLiteral("mysql/orders/list.sql"));
        QVERIFY(m1.has_value());
        QCOMPARE(m1->dialectKey, databaseKindKey(DatabaseKind::MySQL));
        QCOMPARE(m1->database, QStringLiteral("shop"));

        const auto m2 = matchGitScriptRule(loaded, QStringLiteral("other/query.sql"));
        QVERIFY(m2.has_value());
        QCOMPARE(m2->dialectKey, databaseKindKey(DatabaseKind::PostgreSQL));
    }

    void repoRegistryAndDesktopWidgetsSmoke() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dataDir = tmp.filePath(QStringLiteral("app"));
        QVERIFY(QDir().mkpath(dataDir));
        const QString r1 = tmp.filePath(QStringLiteral("repo1"));
        const QString r2 = tmp.filePath(QStringLiteral("repo2"));
        QVERIFY(QDir().mkpath(r1) && QDir().mkpath(r2));

        addMountedGitRepo(dataDir, r1, QStringLiteral("Repo One"));
        addMountedGitRepo(dataDir, r2, QStringLiteral("Repo Two"));
        QCOMPARE(loadMountedGitRepos(dataDir).size(), 2);
        QCOMPARE(loadActiveGitRepoPath(dataDir), QDir::cleanPath(QFileInfo(r2).canonicalFilePath()));
        removeMountedGitRepo(dataDir, r2);
        QCOMPARE(loadMountedGitRepos(dataDir).size(), 1);

        // SqlDiffView smoke test
        SqlDiffView diffView;
        diffView.setDiffTexts(QStringLiteral("HEAD"), QStringLiteral("SELECT 1;\nSELECT 2;\n"),
                              QStringLiteral("Working"), QStringLiteral("SELECT 1;\nSELECT 3;\n"),
                              DatabaseKind::PostgreSQL, QStringLiteral("a.sql"));
        QCOMPARE(diffView.hunkCount(), 1);
        diffView.setSideBySide(false);
        QVERIFY(!diffView.isSideBySide());
        diffView.setSideBySide(true);
        QVERIFY(diffView.isSideBySide());

        // EditorGitGutter smoke test
        SqlEditor editor;
        editor.setPlainText(QStringLiteral("SELECT 1;\nSELECT 3;\n"));
        editor.gitGutter()->setBaselineText(r1, QStringLiteral("a.sql"), QStringLiteral("SELECT 1;\nSELECT 2;\n"), true);
        QCOMPARE(editor.gitGutter()->hunkCount(), 1);
        QVERIFY(editor.gitGutter()->revertHunkAtLine(2));
        QCOMPARE(editor.toPlainText(), QStringLiteral("SELECT 1;\nSELECT 2;\n"));
    }

    void scriptRepoSidebarCompletesScanWithoutLoopAndHasDistinctIcons() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dataDir = tmp.filePath(QStringLiteral("appdata"));
        const QString repoDir = tmp.filePath(QStringLiteral("queries"));
        QVERIFY(QDir().mkpath(repoDir));
        QVERIFY(initTempRepo(repoDir));
        QVERIFY(writeUtf8File(repoDir + QStringLiteral("/sql/users.sql"), QStringLiteral("SELECT 1;\n")));
        QVERIFY(writeUtf8File(repoDir + QStringLiteral("/.gitignore"), QStringLiteral("*.log\n")));
        QVERIFY(runLocalGit(repoDir, QStringList{QStringLiteral("add"), QStringLiteral("sql/users.sql")}));
        QVERIFY(runLocalGit(repoDir, QStringList{QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("init")}));
        QVERIFY(writeUtf8File(repoDir + QStringLiteral("/sql/orders.sql"), QStringLiteral("SELECT 2;\nSELECT 3;\nSELECT 4;\n")));

        ScriptRepoSidebar sidebar(dataDir);
        sidebar.resize(300, 520);
        sidebar.mountAndActivateRepo(repoDir, QStringLiteral("queries"));
        sidebar.show();

        auto findStatus = [&] {
            for (QLabel *l : sidebar.findChildren<QLabel *>(QStringLiteral("muted"))) {
                if (l->text().contains(QStringLiteral("分支")) || l->text().contains(QStringLiteral("正在扫描")))
                    return l;
            }
            return static_cast<QLabel *>(nullptr);
        };
        QTRY_VERIFY_WITH_TIMEOUT(findStatus() != nullptr && !findStatus()->text().contains(QStringLiteral("正在扫描")), 5000);
        QVERIFY(findStatus()->text().contains(QStringLiteral("分支")));

        // Verify watcher does not re-trigger an endless rescan loop after completion.
        QTest::qWait(1000);
        QVERIFY(findStatus() != nullptr && !findStatus()->text().contains(QStringLiteral("正在扫描")));
        QVERIFY(findStatus()->text().contains(QStringLiteral("分支")));

        auto *tree = sidebar.findChild<QTreeWidget *>(QStringLiteral("scriptRepoTree"));
        QVERIFY(tree != nullptr);
        tree->expandAll();
        QTreeWidgetItem *ordersItem = nullptr;
        for (int i = 0; i < tree->topLevelItemCount(); ++i) {
            QTreeWidgetItem *top = tree->topLevelItem(i);
            for (int j = 0; j < top->childCount(); ++j) {
                QTreeWidgetItem *ch = top->child(j);
                if (ch->text(0).contains(QStringLiteral("orders.sql")))
                    ordersItem = ch;
            }
        }
        QVERIFY(ordersItem != nullptr);
        QCOMPARE(ordersItem->data(0, Qt::UserRole + 6).toInt(), 3);
        tree->setCurrentItem(ordersItem);

        auto *pullBtn = sidebar.findChild<QToolButton *>(QStringLiteral("scriptRepoPull"));
        auto *pushBtn = sidebar.findChild<QToolButton *>(QStringLiteral("scriptRepoPush"));
        auto *refreshBtn = sidebar.findChild<QToolButton *>(QStringLiteral("scriptRepoRefresh"));
        auto *openBtn = sidebar.findChild<QToolButton *>(QStringLiteral("scriptRepoOpenPanel"));
        QVERIFY(pullBtn && pushBtn && refreshBtn && openBtn);

        const QImage pullImg = pullBtn->icon().pixmap(16, 16).toImage();
        const QImage pushImg = pushBtn->icon().pixmap(16, 16).toImage();
        const QImage refreshImg = refreshBtn->icon().pixmap(16, 16).toImage();
        QVERIFY(!pullImg.isNull() && !pushImg.isNull() && !refreshImg.isNull());
        QVERIFY(pullImg != refreshImg);
        QVERIFY(pushImg != refreshImg);
        QVERIFY(pullImg != pushImg);

        const QString captureDir = qEnvironmentVariable("QUESAIL_SCRIPT_REPO_CAPTURE");
        if (!captureDir.isEmpty()) {
            QDir().mkpath(captureDir);
            QTest::qWait(60);
            sidebar.grab().save(QDir(captureDir).filePath(QStringLiteral("script_repo_sidebar.png")));
        }
    }

    void scriptRepoSidebarWorksWithoutGitForLocalFolders() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dataDir = tmp.filePath(QStringLiteral("appdata"));
        const QString plainDir = tmp.filePath(QStringLiteral("local-sql"));
        QVERIFY(writeUtf8File(plainDir + QStringLiteral("/sub/report.sql"), QStringLiteral("SELECT 42;\n")));

        ScriptRepoSidebar sidebar(dataDir);
        sidebar.resize(300, 480);
        sidebar.mountAndActivateRepo(plainDir, QStringLiteral("local-sql"));
        sidebar.show();

        auto *statusLbl = sidebar.findChild<QLabel *>(QStringLiteral("muted"));
        QVERIFY(statusLbl != nullptr);
        QList<QLabel *> labels = sidebar.findChildren<QLabel *>(QStringLiteral("muted"));
        auto findStatus = [&] {
            for (QLabel *l : labels) {
                if (l->text().contains(QStringLiteral("个脚本")) || l->text().contains(QStringLiteral("正在扫描")))
                    return l;
            }
            return static_cast<QLabel *>(nullptr);
        };
        QTRY_VERIFY_WITH_TIMEOUT(findStatus() && findStatus()->text().contains(QStringLiteral("本地目录 · 1 个脚本")), 5000);
        QVERIFY(sidebar.findChild<QWidget *>(QStringLiteral("scriptRepoBranchSelect"))->isHidden());
        QVERIFY(sidebar.findChild<QWidget *>(QStringLiteral("scriptRepoPull"))->isHidden());
        QVERIFY(sidebar.findChild<QWidget *>(QStringLiteral("scriptRepoPush"))->isHidden());
        QVERIFY(sidebar.findChild<QWidget *>(QStringLiteral("scriptRepoOpenPanel"))->isHidden());
        QVERIFY(sidebar.findChild<QWidget *>(QStringLiteral("scriptRepoRefresh"))->isVisible());

        const QString captureDir = qEnvironmentVariable("QUESAIL_SCRIPT_REPO_CAPTURE");
        if (!captureDir.isEmpty()) {
            QDir().mkpath(captureDir);
            QTest::qWait(60);
            sidebar.grab().save(QDir(captureDir).filePath(QStringLiteral("local_folder_sidebar.png")));
        }

        // Now simulate missing git executable on a directory that has a .git marker.
        const QString gitDir = tmp.filePath(QStringLiteral("repo-no-git"));
        QVERIFY(initTempRepo(gitDir));
        QVERIFY(writeUtf8File(gitDir + QStringLiteral("/main.sql"), QStringLiteral("SELECT 99;\n")));
        const QString emptyBin = tmp.filePath(QStringLiteral("empty-bin"));
        QVERIFY(QDir().mkpath(emptyBin));
        const QByteArray prevPath = qgetenv("PATH");
        const auto restorePath = qScopeGuard([&] { qputenv("PATH", prevPath); });
        qputenv("PATH", emptyBin.toUtf8());

        sidebar.mountAndActivateRepo(gitDir, QStringLiteral("repo-no-git"));
        QTRY_VERIFY_WITH_TIMEOUT(findStatus() && findStatus()->text().contains(QStringLiteral("未检测到 Git")), 5000);
        QVERIFY(findStatus()->text().contains(QStringLiteral("1 个脚本")));
        QVERIFY(sidebar.findChild<QWidget *>(QStringLiteral("scriptRepoPull"))->isHidden());
        QVERIFY(sidebar.findChild<QWidget *>(QStringLiteral("scriptRepoPush"))->isHidden());
        QVERIFY(sidebar.findChild<QWidget *>(QStringLiteral("scriptRepoRefresh"))->isVisible());
    }

    void scriptRepoSidebarSwitchesFastAndPrunesBuildDirs() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dataDir = tmp.filePath(QStringLiteral("appdata"));
        const QString repoA = tmp.filePath(QStringLiteral("repo-a"));
        const QString repoB = tmp.filePath(QStringLiteral("repo-b"));
        QVERIFY(writeUtf8File(repoA + QStringLiteral("/sql/alpha.sql"), QStringLiteral("SELECT 1;\n")));
        QVERIFY(writeUtf8File(repoA + QStringLiteral("/build/CMakeCache.txt"), QStringLiteral("# cache\n")));
        QVERIFY(writeUtf8File(repoA + QStringLiteral("/build/generated.sql"), QStringLiteral("SELECT 999;\n")));
        QVERIFY(writeUtf8File(repoA + QStringLiteral("/.git/objects/ab/cd.sql"), QStringLiteral("SELECT 0;\n")));
        QVERIFY(writeUtf8File(repoA + QStringLiteral("/managed_components/foo/bar.sql"), QStringLiteral("SELECT 0;\n")));
        QVERIFY(writeUtf8File(repoB + QStringLiteral("/sql/beta.sql"), QStringLiteral("SELECT 2;\nSELECT 3;\n")));

        const auto pruned = quesail::listGitRepositoryFiles(repoA, true, {}, 500);
        QStringList rels;
        for (const auto &e : pruned)
            rels.append(e.relativePath);
        QVERIFY(rels.contains(QStringLiteral("sql/alpha.sql")));
        QVERIFY(!rels.contains(QStringLiteral("build/generated.sql")));
        QVERIFY(!rels.contains(QStringLiteral(".git/objects/ab/cd.sql")));
        QVERIFY(!rels.contains(QStringLiteral("managed_components/foo/bar.sql")));

        ScriptRepoSidebar sidebar(dataDir);
        sidebar.resize(300, 480);
        sidebar.mountAndActivateRepo(repoA, QStringLiteral("repo-a"));
        sidebar.mountAndActivateRepo(repoB, QStringLiteral("repo-b"));
        sidebar.show();

        auto *tree = sidebar.findChild<QTreeWidget *>(QStringLiteral("scriptRepoTree"));
        auto *combo = sidebar.findChild<QComboBox *>(QStringLiteral("scriptRepoSelect"));
        QVERIFY(tree && combo);

        auto treeContains = [&](const QString &name) {
            std::function<bool(QTreeWidgetItem *)> visit = [&](QTreeWidgetItem *p) {
                const int n = p ? p->childCount() : tree->topLevelItemCount();
                for (int i = 0; i < n; ++i) {
                    QTreeWidgetItem *it = p ? p->child(i) : tree->topLevelItem(i);
                    if (it->text(0).contains(name) || visit(it))
                        return true;
                }
                return false;
            };
            return visit(nullptr);
        };

        QTRY_VERIFY_WITH_TIMEOUT(treeContains(QStringLiteral("beta.sql")), 5000);
        const int idxA = combo->findData(QFileInfo(repoA).canonicalFilePath());
        const int idxB = combo->findData(QFileInfo(repoB).canonicalFilePath());
        QVERIFY(idxA >= 0 && idxB >= 0);

        combo->setCurrentIndex(idxA);
        QCOMPARE(sidebar.activeRepoPath(), QFileInfo(repoA).canonicalFilePath());
        QTRY_VERIFY_WITH_TIMEOUT(treeContains(QStringLiteral("alpha.sql")), 5000);
        QVERIFY(!treeContains(QStringLiteral("generated.sql")));

        // Switching back to cached repoB displays beta.sql right after popup dismissal (~1 frame) without blocking.
        combo->setCurrentIndex(idxB);
        QCOMPARE(sidebar.activeRepoPath(), QFileInfo(repoB).canonicalFilePath());
        QTRY_VERIFY_WITH_TIMEOUT(treeContains(QStringLiteral("beta.sql")), 150);

        // Rapid A -> B -> A -> B switches must never stall on scanning and must converge on repoB.
        combo->setCurrentIndex(idxA);
        combo->setCurrentIndex(idxB);
        combo->setCurrentIndex(idxA);
        combo->setCurrentIndex(idxB);
        QCOMPARE(sidebar.activeRepoPath(), QFileInfo(repoB).canonicalFilePath());
        QTRY_VERIFY_WITH_TIMEOUT(treeContains(QStringLiteral("beta.sql")), 500);
        for (QLabel *l : sidebar.findChildren<QLabel *>(QStringLiteral("muted"))) {
            QVERIFY(!l->text().contains(QStringLiteral("正在扫描")));
        }
        QTRY_COMPARE_WITH_TIMEOUT(loadActiveGitRepoPath(dataDir), QFileInfo(repoB).canonicalFilePath(), 5000);
    }

    void gitLsFilesRespectsGitignoreAndLocalOnlyBranches() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString repo = tmp.path();
        QVERIFY(initTempRepo(repo));
        QVERIFY(writeUtf8File(repo + QStringLiteral("/.gitignore"), QStringLiteral("ignored_build/\n")));
        QVERIFY(writeUtf8File(repo + QStringLiteral("/sql/tracked.sql"), QStringLiteral("SELECT 1;\n")));
        QVERIFY(writeUtf8File(repo + QStringLiteral("/ignored_build/huge.sql"), QStringLiteral("SELECT 2;\n")));
        QVERIFY(writeUtf8File(repo + QStringLiteral("/src/main.c"), QStringLiteral("int main(void) { return 0; }\n")));
        QVERIFY(runLocalGit(repo, QStringList{QStringLiteral("add"), QStringLiteral(".gitignore"),
                                              QStringLiteral("sql/tracked.sql"), QStringLiteral("src/main.c")}));
        QVERIFY(runLocalGit(repo, QStringList{QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("init")}));
        QVERIFY(writeUtf8File(repo + QStringLiteral("/sql/untracked.sql"), QStringLiteral("SELECT 3;\n")));

        // Add a fake remote ref to verify includeRemotes=false skips refs/remotes.
        QVERIFY(runLocalGit(repo, QStringList{QStringLiteral("update-ref"), QStringLiteral("refs/remotes/origin/main"), QStringLiteral("HEAD")}));
        const auto allBranches = quesail::listGitBranches(repo, quesail::cancellation(), true);
        const auto localBranches = quesail::listGitBranches(repo, quesail::cancellation(), false);
        bool sawRemoteInAll = false;
        for (const auto &b : allBranches) {
            if (b.isRemote)
                sawRemoteInAll = true;
        }
        QVERIFY(sawRemoteInAll);
        QVERIFY(!localBranches.isEmpty());
        for (const auto &b : localBranches)
            QVERIFY(!b.isRemote);

        const auto entries = quesail::listGitRepositoryFiles(repo, true, {}, 500);
        QStringList rels;
        for (const auto &e : entries)
            rels.append(e.relativePath);
        QVERIFY(rels.contains(QStringLiteral("sql/tracked.sql")));
        QVERIFY(rels.contains(QStringLiteral("sql/untracked.sql")));
        QVERIFY(!rels.contains(QStringLiteral("ignored_build/huge.sql")));
        QVERIFY(!rels.contains(QStringLiteral("src/main.c")));

        QCOMPARE(quesail::countScriptFileLinesBounded(repo + QStringLiteral("/sql/tracked.sql")), 1);
    }

    void scriptRepoSidebarLazyPopulatesLargeRepoAndSwitchesInstantly() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dataDir = tmp.filePath(QStringLiteral("appdata"));
        const QString largeRepo = tmp.filePath(QStringLiteral("large-sql"));
        const QString smallRepo = tmp.filePath(QStringLiteral("small-sql"));
        for (int d = 0; d < 10; ++d) {
            const QString dirName = QStringLiteral("dir%1").arg(d, 2, 10, QLatin1Char('0'));
            for (int f = 0; f < 20; ++f) {
                QVERIFY(writeUtf8File(
                    QStringLiteral("%1/%2/q%3.sql").arg(largeRepo, dirName).arg(f, 2, 10, QLatin1Char('0')),
                    QStringLiteral("SELECT %1;\n").arg(f)));
            }
        }
        QVERIFY(writeUtf8File(smallRepo + QStringLiteral("/tiny.sql"), QStringLiteral("SELECT 1;\n")));

        ScriptRepoSidebar sidebar(dataDir);
        sidebar.resize(300, 480);
        sidebar.mountAndActivateRepo(largeRepo, QStringLiteral("large"));
        sidebar.mountAndActivateRepo(smallRepo, QStringLiteral("small"));
        sidebar.show();

        auto *tree = sidebar.findChild<QTreeWidget *>(QStringLiteral("scriptRepoTree"));
        auto *combo = sidebar.findChild<QComboBox *>(QStringLiteral("scriptRepoSelect"));
        QVERIFY(tree && combo);
        QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() == 1, 5000);

        const int idxLarge = combo->findData(QFileInfo(largeRepo).canonicalFilePath());
        const int idxSmall = combo->findData(QFileInfo(smallRepo).canonicalFilePath());
        QVERIFY(idxLarge >= 0 && idxSmall >= 0);

        // Switch to 200-file repo: only 10 top-level dirs + 1 placeholder child each (lazy).
        combo->setCurrentIndex(idxLarge);
        QTRY_COMPARE_WITH_TIMEOUT(tree->topLevelItemCount(), 10, 5000);
        QTreeWidgetItem *dir00 = tree->topLevelItem(0);
        QVERIFY(dir00 != nullptr);
        QCOMPARE(dir00->childCount(), 1);
        QVERIFY(dir00->child(0)->data(0, Qt::UserRole + 12).toBool()); // kRoleLazyPlaceholder

        // Expanding dir00 materializes its 20 SQL files immediately.
        dir00->setExpanded(true);
        QCOMPARE(dir00->childCount(), 20);
        QVERIFY(!dir00->child(0)->data(0, Qt::UserRole + 12).toBool());

        // Switching away and back hits cache cleanly and stays lazy.
        combo->setCurrentIndex(idxSmall);
        QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() == 1 && tree->topLevelItem(0)->text(0).contains(QStringLiteral("tiny.sql")), 500);
        combo->setCurrentIndex(idxLarge);
        QTRY_COMPARE_WITH_TIMEOUT(tree->topLevelItemCount(), 10, 500);
        QTreeWidgetItem *dir00Again = tree->topLevelItem(0);
        QVERIFY(dir00Again != nullptr);
        QCOMPARE(dir00Again->childCount(), 1);
        QVERIFY(dir00Again->child(0)->data(0, Qt::UserRole + 12).toBool());
        QCOMPARE(tree->horizontalScrollBarPolicy(), Qt::ScrollBarAlwaysOff);
        dir00Again->setExpanded(true);
        QCOMPARE(dir00Again->childCount(), 20);
        tree->viewport()->repaint();
        QCoreApplication::processEvents();
        QVERIFY(dir00Again->isExpanded());
    }

    void scriptRepoSidebarPatchesGitStatusInPlaceAndUsesLazyThreshold() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dataDir = tmp.filePath(QStringLiteral("appdata"));
        const QString repoDir = tmp.filePath(QStringLiteral("medium-repo"));
        QVERIFY(initTempRepo(repoDir));
        for (int d = 0; d < 6; ++d) {
            for (int f = 0; f < 10; ++f) {
                QVERIFY(writeUtf8File(
                    QStringLiteral("%1/d%2/f%3.sql").arg(repoDir).arg(d).arg(f),
                    QStringLiteral("SELECT %1;\n").arg(f)));
            }
        }
        QVERIFY(runLocalGit(repoDir, QStringList{QStringLiteral("add"), QStringLiteral(".")}));
        QVERIFY(runLocalGit(repoDir, QStringList{QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("init")}));

        ScriptRepoSidebar sidebar(dataDir);
        sidebar.resize(300, 480);
        sidebar.mountAndActivateRepo(repoDir, QStringLiteral("medium"));
        sidebar.show();

        auto *tree = sidebar.findChild<QTreeWidget *>(QStringLiteral("scriptRepoTree"));
        QVERIFY(tree != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(tree->topLevelItemCount(), 6, 5000);
        QTreeWidgetItem *d0 = tree->topLevelItem(0);
        QVERIFY(d0 != nullptr && d0->childCount() == 1);
        QVERIFY(d0->child(0)->data(0, Qt::UserRole + 12).toBool());
        d0->setExpanded(true);
        QCOMPARE(d0->childCount(), 10);

        // Modify a file and trigger silent refresh; expanded folder must stay expanded and reflect status.
        QVERIFY(writeUtf8File(repoDir + QStringLiteral("/d0/f0.sql"), QStringLiteral("SELECT 999;\n")));
        sidebar.refreshIfStale(0);
        QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() == 6 &&
                                 tree->topLevelItem(0)->isExpanded() &&
                                 tree->topLevelItem(0)->childCount() == 10 &&
                                 tree->topLevelItem(0)->child(0)->text(0).contains(QStringLiteral("[M]")), 5000);
        tree->viewport()->repaint();
        QVERIFY(tree->topLevelItem(0)->isExpanded());
    }

    void selectPopupClosesSynchronouslyWithoutHoverDeadZone() {
        if (!dynamic_cast<quesail::ui::ChromeStyle *>(QApplication::style()))
            QApplication::setStyle(new quesail::ui::ChromeStyle);
        quesail::ui::MenuPopupStyle menuPopupStyle;
        qApp->installEventFilter(&menuPopupStyle);
        const auto removeFilter = qScopeGuard([&] { qApp->removeEventFilter(&menuPopupStyle); });
        QCOMPARE(QApplication::style()->styleHint(QStyle::SH_Menu_FlashTriggeredItem), 0);
        QCOMPARE(QApplication::style()->styleHint(QStyle::SH_Menu_FadeOutOnHide), 0);

        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dataDir = tmp.filePath(QStringLiteral("appdata"));
        const QString plainDir = tmp.filePath(QStringLiteral("plain-folder"));
        const QString gitDir = tmp.filePath(QStringLiteral("git-folder"));
        QVERIFY(writeUtf8File(plainDir + QStringLiteral("/a.sql"), QStringLiteral("SELECT 1;\n")));
        QVERIFY(initTempRepo(gitDir));
        QVERIFY(writeUtf8File(gitDir + QStringLiteral("/b.sql"), QStringLiteral("SELECT 2;\n")));
        QVERIFY(runLocalGit(gitDir, QStringList{QStringLiteral("add"), QStringLiteral(".")}));
        QVERIFY(runLocalGit(gitDir, QStringList{QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("init")}));

        ScriptRepoSidebar sidebar(dataDir);
        sidebar.resize(300, 480);
        sidebar.mountAndActivateRepo(plainDir, QStringLiteral("plain"));
        sidebar.mountAndActivateRepo(gitDir, QStringLiteral("git"));
        sidebar.show();

        auto *tree = sidebar.findChild<QTreeWidget *>(QStringLiteral("scriptRepoTree"));
        auto *repoSelect = sidebar.findChild<QComboBox *>(QStringLiteral("scriptRepoSelect"));
        QVERIFY(tree != nullptr && repoSelect != nullptr);
        QVERIFY(tree->hasMouseTracking());
        QVERIFY(tree->viewport() != nullptr && tree->viewport()->hasMouseTracking());
        QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() == 1, 5000);

        const int idxPlain = repoSelect->findData(QFileInfo(plainDir).canonicalFilePath());
        const int idxGit = repoSelect->findData(QFileInfo(gitDir).canonicalFilePath());
        QVERIFY(idxPlain >= 0 && idxGit >= 0);

        // Switching repo via showPopup/hidePopup must dismiss popup synchronously with no stale grab.
        repoSelect->showPopup();
        QWidget *popup = repoSelect->view() ? repoSelect->view()->window() : nullptr;
        QVERIFY(popup != nullptr);
        repoSelect->hidePopup();
        QVERIFY(!popup->isVisible());
        QVERIFY(QApplication::activePopupWidget() == nullptr);

        // Switch plain <-> git and verify the tree remains enabled with updatesEnabled.
        repoSelect->setCurrentIndex(idxPlain);
        QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() == 1 &&
                                 tree->topLevelItem(0)->text(0).contains(QStringLiteral("a.sql")), 5000);
        QVERIFY(tree->isEnabled() && tree->updatesEnabled());

        repoSelect->setCurrentIndex(idxGit);
        QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() == 1 &&
                                 tree->topLevelItem(0)->text(0).contains(QStringLiteral("b.sql")), 5000);
        QVERIFY(tree->isEnabled() && tree->updatesEnabled());
    }
};

QTEST_MAIN(GitVersioningTest)
#include "git_versioning_test.moc"
