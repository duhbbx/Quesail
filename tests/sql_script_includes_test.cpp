// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/database.hpp"
#include "quesail/sql_script_includes.hpp"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

namespace {
void writeFile(const QString &path, const QString &text) {
    QDir().mkpath(QFileInfo(path).dir().absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        qFatal("Cannot write fixture %s", qPrintable(path));
    f.write(text.toUtf8());
}
} // namespace

class SqlScriptIncludesTest final : public QObject {
    Q_OBJECT

private slots:
    void expandsAllDirectiveSyntaxesRecursively() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString root = dir.path();

        writeFile(root + QStringLiteral("/ddl/users.sql"),
                  QStringLiteral("CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT);"));
        writeFile(root + QStringLiteral("/seed/a.sql"),
                  QStringLiteral("INSERT INTO users (id, name) VALUES (1, 'Alice');\n@include b.sql\n"));
        writeFile(root + QStringLiteral("/seed/b.sql"),
                  QStringLiteral("INSERT INTO users (id, name) VALUES (2, 'Bob');"));
        writeFile(root + QStringLiteral("/sub/c.sql"),
                  QStringLiteral("INSERT INTO users (id, name) VALUES (3, 'Carol');"));
        writeFile(root + QStringLiteral("/sub/d.sql"),
                  QStringLiteral("INSERT INTO users (id, name) VALUES (4, 'Dave');"));
        writeFile(root + QStringLiteral("/sub/e.sql"),
                  QStringLiteral("INSERT INTO users (id, name) VALUES (5, 'Eve');"));
        writeFile(root + QStringLiteral("/sub/f.sql"),
                  QStringLiteral("INSERT INTO users (id, name) VALUES (6, 'Frank');"));

        const QString entry = QStringLiteral(
            "@include ddl/users.sql\n"
            "SOURCE seed/a.sql;\n"
            "\\. sub/c.sql\n"
            "\\i sub/d.sql\n"
            "\\ir sub/e.sql\n"
            "@sub/f.sql\n"
            "SELECT '{{file: sub/c.sql}}';\n"
            "SELECT COUNT(*) FROM users;\n");

        quesail::EditorScriptIncludeOptions opts;
        opts.searchRoots = QStringList{root};
        opts.dialect = quesail::sql::Dialect::SQLite;
        const auto expanded = quesail::expandEditorScriptIncludes(entry, opts);
        QCOMPARE(expanded.includedFiles.size(), 7);
        QVERIFY(expanded.sql.contains(QStringLiteral("CREATE TABLE users")));
        QVERIFY(expanded.sql.contains(QStringLiteral("'Alice'")));
        QVERIFY(expanded.sql.contains(QStringLiteral("'Bob'")));
        QVERIFY(expanded.sql.contains(QStringLiteral("'Carol'")));
        QVERIFY(expanded.sql.contains(QStringLiteral("'Dave'")));
        QVERIFY(expanded.sql.contains(QStringLiteral("'Eve'")));
        QVERIFY(expanded.sql.contains(QStringLiteral("'Frank'")));
        // Inline {{file: ...}} inside string literal MUST NOT be expanded.
        QVERIFY(expanded.sql.contains(QStringLiteral("'{{file: sub/c.sql}}'")));

        // End-to-end execution against temporary SQLite database.
        const QString dbPath = root + QStringLiteral("/test.sqlite");
        { QFile createDb(dbPath); QVERIFY(createDb.open(QIODevice::WriteOnly)); }
        quesail::ConnectionProfile profile;
        profile.driver = quesail::DatabaseKind::SQLite;
        profile.database = dbPath;
        auto session = quesail::connectDatabase(profile);
        QVERIFY(session);
        const auto utf8 = expanded.sql.toUtf8();
        const auto spans = quesail::sql::splitStatements(
            std::string_view(utf8.constData(), utf8.size()), quesail::sql::Dialect::SQLite);
        QVERIFY(!spans.empty());
        quesail::QueryResult lastRes;
        for (const auto &span : spans) {
            const QString stmt = QString::fromUtf8(utf8.constData() + span.begin, int(span.end - span.begin)).trimmed();
            if (stmt.isEmpty()) continue;
            lastRes = session->execute(stmt, quesail::QueryLimits{}, quesail::cancellation());
            QVERIFY2(lastRes.error.isEmpty(), qPrintable(lastRes.error + QStringLiteral(" | ") + stmt));
        }
        QVERIFY(!lastRes.rows.isEmpty());
        QCOMPARE(lastRes.rows.first().first().toInt(), 6);
    }

    void expandsInlineFileTemplateAndSourceComments() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        writeFile(dir.path() + QStringLiteral("/cond.sql"), QStringLiteral("WHERE active = 1"));
        const QString sql = QStringLiteral("SELECT * FROM orders {{file: cond.sql}};");
        quesail::EditorScriptIncludeOptions opts;
        opts.searchRoots = QStringList{dir.path()};
        opts.emitSourceComments = true;
        const auto out = quesail::expandEditorScriptIncludes(sql, opts);
        QCOMPARE(out.includedFiles.size(), 1);
        QVERIFY(out.sql.contains(QStringLiteral("-- >>> @include cond.sql")));
        QVERIFY(out.sql.contains(QStringLiteral("WHERE active = 1")));
        QVERIFY(out.sql.contains(QStringLiteral("-- <<< end cond.sql")));
    }

    void ignoresCommentsStringsAndVariables() {
        const QString sql = QStringLiteral(
            "-- @include missing.sql\n"
            "/* SOURCE missing2.sql */\n"
            "SET @counter := 1;\n"
            "SELECT @@VERSION, '@include missing3.sql', 'SOURCE missing4.sql';\n");
        quesail::EditorScriptIncludeOptions opts;
        const auto out = quesail::expandEditorScriptIncludes(sql, opts);
        QVERIFY(out.includedFiles.isEmpty());
        QVERIFY(out.sql.contains(QStringLiteral("SET @counter := 1;")));
        QVERIFY(out.sql.contains(QStringLiteral("SELECT @@VERSION")));
    }

    void detectsCircularAndMissingIncludes() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        writeFile(dir.path() + QStringLiteral("/a.sql"), QStringLiteral("@include b.sql\n"));
        writeFile(dir.path() + QStringLiteral("/b.sql"), QStringLiteral("@include a.sql\n"));

        quesail::EditorScriptIncludeOptions opts;
        opts.searchRoots = QStringList{dir.path()};

        bool threwCycle = false;
        try {
            (void)quesail::expandEditorScriptIncludes(QStringLiteral("@include a.sql"), opts);
        } catch (const std::exception &e) {
            threwCycle = QString::fromUtf8(e.what()).contains(QStringLiteral("循环"));
        }
        QVERIFY(threwCycle);

        bool threwMissing = false;
        try {
            (void)quesail::expandEditorScriptIncludes(QStringLiteral("@include does_not_exist.sql"), opts);
        } catch (const std::exception &e) {
            threwMissing = QString::fromUtf8(e.what()).contains(QStringLiteral("无法定位"));
        }
        QVERIFY(threwMissing);
    }

    void parsesIncludeAtCursorAndListsRepoScripts() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        writeFile(dir.path() + QStringLiteral("/init.sql"), QStringLiteral("SELECT 1;"));
        writeFile(dir.path() + QStringLiteral("/nested/step1.sql"), QStringLiteral("SELECT 2;"));
        writeFile(dir.path() + QStringLiteral("/.git/ignored.sql"), QStringLiteral("SELECT 3;"));
        writeFile(dir.path() + QStringLiteral("/node_modules/ignored2.sql"), QStringLiteral("SELECT 4;"));
        writeFile(dir.path() + QStringLiteral("/notes.txt"), QStringLiteral("ignore me"));

        const QStringList listed = quesail::listAvailableScriptIncludePaths({}, QStringList{dir.path()});
        QCOMPARE(listed, (QStringList{QStringLiteral("init.sql"), QStringLiteral("nested/step1.sql")}));

        const QString line1 = QStringLiteral("@include \"nested/dir with space/a.sql\"");
        const auto m1 = quesail::parseScriptIncludeAtPosition(line1, 14);
        QVERIFY(m1.has_value());
        QCOMPARE(m1->target, QStringLiteral("nested/dir with space/a.sql"));
        QVERIFY(m1->preferCurrentDir);

        const QString line2 = QStringLiteral("SELECT * FROM t {{file: init.sql}}");
        const auto m2 = quesail::parseScriptIncludeAtPosition(line2, 24);
        QVERIFY(m2.has_value());
        QCOMPARE(m2->target, QStringLiteral("init.sql"));
        QVERIFY(m2->inlineTemplate);

        const auto m3 = quesail::parseScriptIncludeAtPosition(QStringLiteral("SELECT @@VERSION"), 10);
        QVERIFY(!m3.has_value());
    }
};

QTEST_MAIN(SqlScriptIncludesTest)
#include "sql_script_includes_test.moc"
