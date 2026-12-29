// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor.hpp"
#include "editor_git_gutter.hpp"
#include "git_repo_registry.hpp"
#include "navigation_pane.hpp"
#include "quesail/git_diff_engine.hpp"
#include "quesail/git_workspace.hpp"
#include "sidebar_workspace.hpp"
#include "sql_diff_view.hpp"

#include <QDir>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>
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
};

QTEST_MAIN(GitVersioningTest)
#include "git_versioning_test.moc"
