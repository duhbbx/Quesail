// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/metadata_cache.hpp"
#include "quesail/session_language_sync.hpp"
#include "quesail/sql/compiler/compiler.hpp"

#include <QTest>

using namespace quesail;
namespace sc = quesail::sql::compiler;

namespace {

class MockSessionDb final : public Database {
public:
    DatabaseKind kind;
    QString payload;
    QStringList extRows;
    int optionsMask = 0;
    int compatLevel = 160;

    explicit MockSessionDb(DatabaseKind k) : kind(k) {}

    QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
        QueryResult r;
        if (sql.contains(QLatin1String("@@sql_mode"), Qt::CaseInsensitive)) {
            r.columns = QStringList{QStringLiteral("@@sql_mode")};
            r.rows.push_back(QVector<QVariant>{payload});
        } else if (sql.contains(QLatin1String("@@OPTIONS"), Qt::CaseInsensitive)) {
            r.columns = QStringList{QStringLiteral("opts"), QStringLiteral("lvl")};
            r.rows.push_back(QVector<QVariant>{optionsMask, compatLevel});
        } else if (sql.contains(QLatin1String("pg_extension"), Qt::CaseInsensitive)) {
            r.columns = QStringList{QStringLiteral("extname")};
            for (int i = 0; i < int(extRows.size()); ++i)
                r.rows.push_back(QVector<QVariant>{extRows.at(i)});
        } else if (sql.contains(QLatin1String("sql_compatibility"), Qt::CaseInsensitive)) {
            r.columns = QStringList{QStringLiteral("sql_compatibility")};
            r.rows.push_back(QVector<QVariant>{payload});
        } else if (sql.contains(QLatin1String("COMPATIBLE_MODE"), Qt::CaseInsensitive)) {
            r.columns = QStringList{QStringLiteral("PARA_VALUE")};
            r.rows.push_back(QVector<QVariant>{payload});
        }
        return r;
    }

    QStringList tables() override { return {}; }
    QString serverVersion() override { return {}; }
};

} // namespace

class SessionLanguageSyncTest final : public QObject {
    Q_OBJECT

private slots:
    void parseMysqlSqlModeFlagsAndCompositeAnsi() {
        SessionLanguageState st;
        parseMysqlSqlModeInto(QStringLiteral("STRICT_TRANS_TABLES,ANSI_QUOTES,NO_BACKSLASH_ESCAPES"),
                              DatabaseKind::MySQL, st);
        QCOMPARE(st.mysqlAnsiQuotes, std::optional<bool>(true));
        QCOMPARE(st.mysqlNoBackslashEscapes, std::optional<bool>(true));
        QCOMPARE(st.mysqlPipesAsConcat, std::optional<bool>(false));
        QCOMPARE(st.mysqlIgnoreSpace, std::optional<bool>(false));
        QVERIFY(!st.mariaDbStrictMode.has_value());

        SessionLanguageState ansi;
        parseMysqlSqlModeInto(QStringLiteral("ANSI"), DatabaseKind::MariaDB, ansi);
        QCOMPARE(ansi.mysqlAnsiQuotes, std::optional<bool>(true));
        QCOMPARE(ansi.mysqlPipesAsConcat, std::optional<bool>(true));
        QCOMPARE(ansi.mysqlIgnoreSpace, std::optional<bool>(true));
        QCOMPARE(ansi.mariaDbStrictMode, std::optional<bool>(false));

        SessionLanguageState mariaStrict;
        parseMysqlSqlModeInto(QStringLiteral("STRICT_ALL_TABLES"), DatabaseKind::MariaDB, mariaStrict);
        QCOMPARE(mariaStrict.mariaDbStrictMode, std::optional<bool>(true));
    }

    void parseSqlServerAndDamengOptions() {
        SessionLanguageState mssql;
        parseSqlServerSessionOptionsInto(32 | 256, mssql);
        QCOMPARE(mssql.sqlServerAnsiNulls, std::optional<bool>(true));
        QCOMPARE(mssql.sqlServerQuotedIdentifier, std::optional<bool>(true));

        parseSqlServerSessionOptionsInto(0, mssql);
        QCOMPARE(mssql.sqlServerAnsiNulls, std::optional<bool>(false));
        QCOMPARE(mssql.sqlServerQuotedIdentifier, std::optional<bool>(false));

        SessionLanguageState dm;
        parseDamengCompatibleModeInto(QStringLiteral("2"), dm);
        QCOMPARE(dm.damengCompatibleMode, std::optional<int>(2));
        parseDamengCompatibleModeInto(QStringLiteral("bad"), dm);
        QCOMPARE(dm.damengCompatibleMode, std::optional<int>(2));
    }

    void statementDetectionAndVariantRoundTrip() {
        QVERIFY(statementMayChangeSessionLanguageState(
            DatabaseKind::MySQL, QStringLiteral("SET SESSION sql_mode = 'ANSI_QUOTES'")));
        QVERIFY(!statementMayChangeSessionLanguageState(
            DatabaseKind::MySQL, QStringLiteral("SELECT * FROM users")));
        QVERIFY(statementMayChangeSessionLanguageState(
            DatabaseKind::SQLServer, QStringLiteral("SET QUOTED_IDENTIFIER OFF")));
        QVERIFY(statementMayChangeSessionLanguageState(
            DatabaseKind::PostgreSQL, QStringLiteral("CREATE EXTENSION vector")));
        QVERIFY(statementMayChangeSessionLanguageState(
            DatabaseKind::Dameng, QStringLiteral("CALL SP_SET_PARA_VALUE(1, 'COMPATIBLE_MODE', 2)")));

        SessionLanguageState orig;
        parseMysqlSqlModeInto(QStringLiteral("ANSI_QUOTES,PIPES_AS_CONCAT"), DatabaseKind::MySQL, orig);
        orig.sqlServerCompatibilityLevel = 150;
        orig.damengCompatibleMode = 4;
        orig.installedExtensions = QStringList{QStringLiteral("vector"), QStringLiteral("citext")};

        const QVariantMap packed = sessionLanguageStateToVariantMap(orig);
        const SessionLanguageState restored = sessionLanguageStateFromVariantMap(packed);
        QCOMPARE(restored.mysqlAnsiQuotes, orig.mysqlAnsiQuotes);
        QCOMPARE(restored.mysqlPipesAsConcat, orig.mysqlPipesAsConcat);
        QCOMPARE(restored.sqlServerCompatibilityLevel, orig.sqlServerCompatibilityLevel);
        QCOMPARE(restored.damengCompatibleMode, orig.damengCompatibleMode);
        QCOMPARE(restored.installedExtensions, (QStringList{QStringLiteral("citext"), QStringLiteral("vector")}));
    }

    void applyMysqlModeChangesCompilerBehavior() {
        const std::string sql = "SELECT \"a\" || \"b\" FROM \"t\"";
        sc::LanguageOptions defaultOpts;
        const auto withoutMode = sc::compile(sc::Dialect::MySQL, sql, defaultOpts);

        SessionLanguageState st;
        parseMysqlSqlModeInto(QStringLiteral("ANSI_QUOTES,PIPES_AS_CONCAT"), DatabaseKind::MySQL, st);
        sc::LanguageOptions syncedOpts;
        applySessionLanguageState(syncedOpts, st, DatabaseKind::MySQL);
        QVERIFY(syncedOpts.mysqlAnsiQuotes);
        QVERIFY(syncedOpts.mysqlPipesAsConcat);
        const auto withMode = sc::compile(sc::Dialect::MySQL, sql, syncedOpts);
        QVERIFY2(withMode->ok(), "Expected ANSI_QUOTES + PIPES_AS_CONCAT compile to succeed");
        QVERIFY(withoutMode->diagnostics.size() >= withMode->diagnostics.size());
    }

    void pgExtensionTypesRegisteredIntoSnapshot() {
        MetadataSnapshot snap;
        snap.driver = DatabaseKind::PostgreSQL;
        snap.sessionLanguageState.installedExtensions = QStringList{
            QStringLiteral("vector"),
            QStringLiteral("postgis"),
            QStringLiteral("citext"),
        };
        registerPgExtensionTypesIntoSnapshot(snap);
        QVERIFY(snap.typeFacts.count("vector") == 1);
        QVERIFY(snap.typeFacts.count("halfvec") == 1);
        QVERIFY(snap.typeFacts.count("geometry") == 1);
        QVERIFY(snap.typeFacts.count("geography") == 1);
        QVERIFY(snap.typeFacts.count("citext") == 1);
        QCOMPARE(snap.typeFacts.at("vector").opaqueName.front(), std::string("vector"));
    }

    void probeMockDatabases() {
        const Cancellation cancel = cancellation();

        MockSessionDb my(DatabaseKind::MySQL);
        my.payload = QStringLiteral("ANSI_QUOTES,PIPES_AS_CONCAT");
        const auto myState = probeSessionLanguageState(my, DatabaseKind::MySQL, cancel);
        QCOMPARE(myState.mysqlAnsiQuotes, std::optional<bool>(true));
        QCOMPARE(myState.mysqlPipesAsConcat, std::optional<bool>(true));

        MockSessionDb mssql(DatabaseKind::SQLServer);
        mssql.optionsMask = 256;
        mssql.compatLevel = 150;
        const auto msState = probeSessionLanguageState(mssql, DatabaseKind::SQLServer, cancel);
        QCOMPARE(msState.sqlServerQuotedIdentifier, std::optional<bool>(true));
        QCOMPARE(msState.sqlServerAnsiNulls, std::optional<bool>(false));
        QCOMPARE(msState.sqlServerCompatibilityLevel, std::optional<int>(150));

        MockSessionDb pg(DatabaseKind::PostgreSQL);
        pg.extRows = QStringList{QStringLiteral("plpgsql"), QStringLiteral("vector")};
        const auto pgState = probeSessionLanguageState(pg, DatabaseKind::PostgreSQL, cancel);
        QCOMPARE(pgState.installedExtensions, (QStringList{QStringLiteral("plpgsql"), QStringLiteral("vector")}));

        MockSessionDb og(DatabaseKind::OpenGauss);
        og.payload = QStringLiteral("A");
        const auto ogState = probeSessionLanguageState(og, DatabaseKind::OpenGauss, cancel);
        QVERIFY(ogState.openGaussMode.has_value());

        MockSessionDb dm(DatabaseKind::Dameng);
        dm.payload = QStringLiteral("4");
        const auto dmState = probeSessionLanguageState(dm, DatabaseKind::Dameng, cancel);
        QCOMPARE(dmState.damengCompatibleMode, std::optional<int>(4));
    }
};

QTEST_GUILESS_MAIN(SessionLanguageSyncTest)
#include "session_language_sync_test.moc"
