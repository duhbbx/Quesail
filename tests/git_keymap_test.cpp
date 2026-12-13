#include "quesail/git_workspace.hpp"
#include "quesail/keymap_presets.hpp"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

namespace {

bool runGitChecked(const QString &workDir, const QStringList &args, QString *stdOut = nullptr) {
    QProcess proc;
    proc.setWorkingDirectory(workDir);
    proc.setStandardInputFile(QProcess::nullDevice());
    proc.start(QStringLiteral("git"), args);
    if (!proc.waitForStarted(5000))
        return false;
    if (!proc.waitForFinished(15000)) {
        proc.kill();
        proc.waitForFinished(2000);
        return false;
    }
    if (stdOut)
        *stdOut = QString::fromUtf8(proc.readAllStandardOutput());
    return proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0;
}

bool writeTextFile(const QString &path, const QString &text) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    const QByteArray bytes = text.toUtf8();
    return f.write(bytes) == bytes.size();
}

const quesail::GitFileStatus *findFile(const QVector<quesail::GitFileStatus> &files, const QString &relPath) {
    for (const auto &f : files) {
        if (f.path == relPath)
            return &f;
    }
    return nullptr;
}

const quesail::ShortcutBinding *findBinding(const quesail::KeymapProfile &profile, const QString &actionId) {
    for (const auto &b : profile.bindings) {
        if (b.actionId == actionId)
            return &b;
    }
    return nullptr;
}

} // namespace

class GitKeymapTest : public QObject {
    Q_OBJECT

private slots:
    void gitWorkspaceInspectDiffAndHistory() {
        if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty())
            QSKIP("git executable not installed");

        QTemporaryDir nonGitDir;
        QVERIFY(nonGitDir.isValid());
        const auto nonGitSummary = quesail::inspectGitWorkspace(nonGitDir.path());
        QVERIFY(!nonGitSummary.isGitRepo);
        QVERIFY(!nonGitSummary.error.isEmpty());

        QTemporaryDir repoDir;
        QVERIFY(repoDir.isValid());
        const QString root = repoDir.path();

        QVERIFY(runGitChecked(root, {QStringLiteral("init")}));
        QVERIFY(runGitChecked(root, {QStringLiteral("config"), QStringLiteral("user.email"),
                                     QStringLiteral("test@quesail.local")}));
        QVERIFY(runGitChecked(root, {QStringLiteral("config"), QStringLiteral("user.name"),
                                     QStringLiteral("Quesail Test")}));

        QVERIFY(writeTextFile(QDir(root).filePath(QStringLiteral("schema.sql")),
                              QStringLiteral("CREATE TABLE users (\n  id INTEGER PRIMARY KEY\n);\n")));
        QVERIFY(writeTextFile(QDir(root).filePath(QStringLiteral("notes.md")),
                              QStringLiteral("# Schema Notes\n")));

        QVERIFY(runGitChecked(root, {QStringLiteral("add"), QStringLiteral("schema.sql"), QStringLiteral("notes.md")}));
        QVERIFY(runGitChecked(root, {QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("Initial schema")}));

        // Modify tracked SQL + markdown, add untracked SQL
        QVERIFY(writeTextFile(QDir(root).filePath(QStringLiteral("schema.sql")),
                              QStringLiteral("CREATE TABLE users (\n  id INTEGER PRIMARY KEY,\n  name TEXT NOT NULL\n);\n")));
        QVERIFY(writeTextFile(QDir(root).filePath(QStringLiteral("notes.md")),
                              QStringLiteral("# Schema Notes\nUpdated\n")));
        QVERIFY(writeTextFile(QDir(root).filePath(QStringLiteral("migration.sql")),
                              QStringLiteral("ALTER TABLE users ADD COLUMN created_at TEXT;\n")));

        const auto summary = quesail::inspectGitWorkspace(root);
        QVERIFY2(summary.isGitRepo, qPrintable(summary.error));
        QVERIFY(!summary.repoRoot.isEmpty());
        QVERIFY(!summary.branch.isEmpty());
        QVERIFY(summary.error.isEmpty());

        const auto *schemaStatus = findFile(summary.files, QStringLiteral("schema.sql"));
        QVERIFY(schemaStatus != nullptr);
        QVERIFY(schemaStatus->isSql);
        QVERIFY(schemaStatus->unstaged);
        QVERIFY(!schemaStatus->staged);

        const auto *notesStatus = findFile(summary.files, QStringLiteral("notes.md"));
        QVERIFY(notesStatus != nullptr);
        QVERIFY(!notesStatus->isSql);
        QVERIFY(notesStatus->unstaged);

        const auto *migrationStatus = findFile(summary.files, QStringLiteral("migration.sql"));
        QVERIFY(migrationStatus != nullptr);
        QVERIFY(migrationStatus->isSql);
        QVERIFY(migrationStatus->statusCode == QLatin1String("??"));
        QVERIFY(migrationStatus->unstaged);

        // Unstaged diff
        const QString unstagedDiff = quesail::readGitFileDiff(summary.repoRoot, QStringLiteral("schema.sql"), false);
        QVERIFY(unstagedDiff.contains(QLatin1String("name TEXT NOT NULL")));

        // Untracked file diff preview
        const QString untrackedDiff = quesail::readGitFileDiff(summary.repoRoot, QStringLiteral("migration.sql"), false);
        QVERIFY(untrackedDiff.contains(QLatin1String("ALTER TABLE users ADD COLUMN created_at TEXT;")));

        // Stage schema.sql and verify staged diff
        QVERIFY(runGitChecked(summary.repoRoot, {QStringLiteral("add"), QStringLiteral("schema.sql")}));
        const auto stagedSummary = quesail::inspectGitWorkspace(root);
        const auto *stagedSchema = findFile(stagedSummary.files, QStringLiteral("schema.sql"));
        QVERIFY(stagedSchema != nullptr);
        QVERIFY(stagedSchema->staged);
        QVERIFY(!stagedSchema->unstaged);

        const QString stagedDiff = quesail::readGitFileDiff(summary.repoRoot, QStringLiteral("schema.sql"), true);
        QVERIFY(stagedDiff.contains(QLatin1String("name TEXT NOT NULL")));

        // Commit history
        const auto history = quesail::listGitHistory(summary.repoRoot, QStringLiteral("schema.sql"), 20);
        QCOMPARE(history.size(), 1);
        QCOMPARE(history.at(0).subject, QStringLiteral("Initial schema"));
        QCOMPARE(history.at(0).author, QStringLiteral("Quesail Test"));
        QVERIFY(!history.at(0).hash.isEmpty());
        QVERIFY(!history.at(0).shortHash.isEmpty());
        QVERIFY(!history.at(0).dateIso.isEmpty());

        // Pre-cancelled operation
        auto cancel = quesail::cancellation();
        cancel->store(true);
        const auto cancelledSummary = quesail::inspectGitWorkspace(root, cancel);
        QVERIFY(!cancelledSummary.isGitRepo);
        QVERIFY(quesail::readGitFileDiff(summary.repoRoot, QStringLiteral("schema.sql"), true, 524288, cancel).isEmpty());
        QVERIFY(quesail::listGitHistory(summary.repoRoot, {}, 20, cancel).isEmpty());
    }

    void builtinKeymapPresetsAndActions() {
        const QStringList requiredActions = {
            QStringLiteral("runQuery"),   QStringLiteral("runStatement"), QStringLiteral("stopQuery"),
            QStringLiteral("formatSql"),  QStringLiteral("explainSql"),   QStringLiteral("findSql"),
            QStringLiteral("replaceSql"), QStringLiteral("foldBlock"),    QStringLiteral("unfoldAll"),
            QStringLiteral("newQuery"),   QStringLiteral("saveFile"),     QStringLiteral("toggleAi"),
        };

        const QList<quesail::KeymapPreset> presets = {
            quesail::KeymapPreset::Default,
            quesail::KeymapPreset::DataGrip,
            quesail::KeymapPreset::VSCode,
            quesail::KeymapPreset::Navicat,
        };

        for (const auto preset : presets) {
            const auto profile = quesail::builtinKeymapProfile(preset);
            QCOMPARE(profile.preset, preset);
            QVERIFY(profile.bindings.size() >= 12);
            QVERIFY(quesail::findShortcutConflicts(profile).isEmpty());

            QSet<QString> ids;
            for (const auto &b : profile.bindings) {
                QVERIFY(!b.actionId.isEmpty());
                QVERIFY(!b.actionLabel.isEmpty());
                QVERIFY(!b.category.isEmpty());
                QVERIFY(!b.sequence.isEmpty());
                ids.insert(b.actionId);
            }
            for (const QString &req : requiredActions)
                QVERIFY2(ids.contains(req), qPrintable(req));

            const QString key = quesail::keymapPresetKey(preset);
            QCOMPARE(quesail::keymapPresetFromKey(key), preset);
            QVERIFY(!quesail::keymapPresetLabel(preset).isEmpty());
        }

        const auto pDefault = quesail::builtinKeymapProfile(quesail::KeymapPreset::Default);
        const auto pDataGrip = quesail::builtinKeymapProfile(quesail::KeymapPreset::DataGrip);
        const auto pVSCode = quesail::builtinKeymapProfile(quesail::KeymapPreset::VSCode);
        const auto pNavicat = quesail::builtinKeymapProfile(quesail::KeymapPreset::Navicat);

        QVERIFY(findBinding(pDataGrip, QStringLiteral("formatSql"))->sequence !=
                findBinding(pDefault, QStringLiteral("formatSql"))->sequence);
        QVERIFY(findBinding(pVSCode, QStringLiteral("runQuery"))->sequence !=
                findBinding(pNavicat, QStringLiteral("runQuery"))->sequence);
    }

    void keymapConflictDetectionAndJsonRoundTrip() {
        auto profile = quesail::builtinKeymapProfile(quesail::KeymapPreset::Default);
        QVERIFY(quesail::findShortcutConflicts(profile).isEmpty());

        // Introduce conflict (using different case/modifier order to verify normalization)
        for (auto &b : profile.bindings) {
            if (b.actionId == QStringLiteral("formatSql"))
                b.sequence = QStringLiteral("ctrl+return");
        }
        profile.preset = quesail::KeymapPreset::Custom;

        const auto conflicts = quesail::findShortcutConflicts(profile);
        QCOMPARE(conflicts.size(), 1);
        QCOMPARE(conflicts.at(0).first, QStringLiteral("Ctrl+Return"));
        QVERIFY(conflicts.at(0).second.contains(QStringLiteral("runQuery")));
        QVERIFY(conflicts.at(0).second.contains(QStringLiteral("formatSql")));

        // Empty sequences must not conflict with each other
        for (auto &b : profile.bindings) {
            if (b.actionId == QStringLiteral("formatSql") || b.actionId == QStringLiteral("explainSql"))
                b.sequence.clear();
        }
        QVERIFY(quesail::findShortcutConflicts(profile).isEmpty());

        // JSON round-trip
        const QJsonObject json = quesail::keymapProfileToJson(profile);
        const QByteArray encoded = QJsonDocument(json).toJson(QJsonDocument::Compact);
        const QJsonDocument decodedDoc = QJsonDocument::fromJson(encoded);
        QVERIFY(decodedDoc.isObject());

        const auto restored = quesail::keymapProfileFromJson(decodedDoc.object());
        QCOMPARE(restored.preset, quesail::KeymapPreset::Custom);
        QCOMPARE(restored.bindings.size(), profile.bindings.size());
        for (int i = 0; i < profile.bindings.size(); ++i) {
            QCOMPARE(restored.bindings.at(i).actionId, profile.bindings.at(i).actionId);
            QCOMPARE(restored.bindings.at(i).actionLabel, profile.bindings.at(i).actionLabel);
            QCOMPARE(restored.bindings.at(i).category, profile.bindings.at(i).category);
            QCOMPARE(restored.bindings.at(i).sequence, profile.bindings.at(i).sequence);
        }

        // Builtin preset JSON round-trip
        const auto vscode = quesail::builtinKeymapProfile(quesail::KeymapPreset::VSCode);
        const auto vscodeRestored = quesail::keymapProfileFromJson(quesail::keymapProfileToJson(vscode));
        QCOMPARE(vscodeRestored.preset, quesail::KeymapPreset::VSCode);
        QCOMPARE(vscodeRestored.bindings.size(), vscode.bindings.size());
        QVERIFY(quesail::findShortcutConflicts(vscodeRestored).isEmpty());
    }
};

QTEST_GUILESS_MAIN(GitKeymapTest)
#include "git_keymap_test.moc"
