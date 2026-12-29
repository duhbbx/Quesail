// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/cn_pg_dba.hpp"
#include "quesail/database.hpp"
#include "quesail/mysql_event_design.hpp"
#include "quesail/namespace_design.hpp"

#include <QtTest/QtTest>
#include <stdexcept>

using namespace quesail;

namespace {

class MockGaussEventDatabase final : public Database {
public:
    QString compatibilityMode = QStringLiteral("M");
    QString schemaName = QStringLiteral("app_m");
    QString timeZone = QStringLiteral("UTC");

    QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
        QueryResult res;
        if (sql.compare(QLatin1String("SHOW sql_compatibility"), Qt::CaseInsensitive) == 0) {
            res.columns = QStringList{QStringLiteral("sql_compatibility")};
            res.rows.append(QVector<QVariant>{compatibilityMode});
            return res;
        }
        if (sql.contains(QLatin1String("current_schema()"), Qt::CaseInsensitive)) {
            res.columns = QStringList{QStringLiteral("current_schema"), QStringLiteral("current_setting")};
            res.rows.append(QVector<QVariant>{schemaName, timeZone});
            return res;
        }
        res.error = QStringLiteral("Unexpected SQL: ") + sql;
        return res;
    }

    QStringList tables() override { return {}; }
    QString serverVersion() override { return QStringLiteral("GaussDB 505.2.0"); }
};

} // namespace

class GaussDbMModeTest final : public QObject {
    Q_OBJECT

private slots:
    void namespaceSqlSupportsGaussCompatibilityModes() {
        const QVector<DatabaseKind> gaussKinds = QVector<DatabaseKind>{
            DatabaseKind::GaussDb,
            DatabaseKind::OpenGauss,
            DatabaseKind::MogDb,
            DatabaseKind::Vastbase,
            DatabaseKind::GBase8c
        };
        const QStringList baseModes = QStringList{
            QStringLiteral("A"),
            QStringLiteral("B"),
            QStringLiteral("C"),
            QStringLiteral("PG")
        };

        for (int i = 0; i < int(gaussKinds.size()); ++i) {
            ConnectionProfile profile;
            profile.driver = gaussKinds.at(i);
            NamespaceDraft draft;
            draft.kind = NamespaceKind::Database;
            draft.name = QStringLiteral("compat_db");

            for (int m = 0; m < int(baseModes.size()); ++m) {
                draft.sqlCompatibility = baseModes.at(m);
                const QString sql = namespaceSql(profile, draft);
                QCOMPARE(sql, QStringLiteral("CREATE DATABASE \"compat_db\" DBCOMPATIBILITY '%1';").arg(baseModes.at(m)));
            }

            draft.sqlCompatibility = QStringLiteral("invalid");
            QVERIFY_EXCEPTION_THROWN(namespaceSql(profile, draft), std::runtime_error);
        }

        // M mode is supported ONLY for GaussDb
        ConnectionProfile gaussDbProfile;
        gaussDbProfile.driver = DatabaseKind::GaussDb;
        NamespaceDraft mDraft;
        mDraft.kind = NamespaceKind::Database;
        mDraft.name = QStringLiteral("mysql_m_app");
        mDraft.sqlCompatibility = QStringLiteral("M");
        QCOMPARE(namespaceSql(gaussDbProfile, mDraft),
                 QStringLiteral("CREATE DATABASE \"mysql_m_app\" DBCOMPATIBILITY 'M';"));

        mDraft.sqlCompatibility = QStringLiteral("m");
        QCOMPARE(namespaceSql(gaussDbProfile, mDraft),
                 QStringLiteral("CREATE DATABASE \"mysql_m_app\" DBCOMPATIBILITY 'M';"));

        const QVector<DatabaseKind> rejectM = QVector<DatabaseKind>{
            DatabaseKind::OpenGauss,
            DatabaseKind::MogDb,
            DatabaseKind::Vastbase,
            DatabaseKind::GBase8c,
            DatabaseKind::OpenTenBase
        };
        for (int i = 0; i < int(rejectM.size()); ++i) {
            ConnectionProfile profile;
            profile.driver = rejectM.at(i);
            NamespaceDraft draft;
            draft.kind = NamespaceKind::Database;
            draft.name = QStringLiteral("reject_m");
            draft.sqlCompatibility = QStringLiteral("M");
            QVERIFY_EXCEPTION_THROWN(namespaceSql(profile, draft), std::runtime_error);
        }
    }

    void cnPgDbaRecognizesGaussDbMModeAndGucs() {
        const QString gaussParams = buildCnPgKeyParamsSql(DatabaseKind::GaussDb);
        QVERIFY(gaussParams.contains(QStringLiteral("'sql_compatibility'")));
        QVERIFY(gaussParams.contains(QStringLiteral("'m_format_behavior_compat_options'")));
        QVERIFY(gaussParams.contains(QStringLiteral("'sql_mode'")));

        const QString ogParams = buildCnPgKeyParamsSql(DatabaseKind::OpenGauss);
        QVERIFY(!ogParams.contains(QStringLiteral("'m_format_behavior_compat_options'")));

        QueryResult compatRes;
        compatRes.columns = QStringList{
            QStringLiteral("version"),
            QStringLiteral("current_database"),
            QStringLiteral("compatibility_mode"),
            QStringLiteral("encoding"),
            QStringLiteral("mode_source")
        };
        compatRes.rows.append(QVector<QVariant>{
            QStringLiteral("GaussDB 505.2.0"),
            QStringLiteral("biz_m"),
            QStringLiteral("m"),
            QStringLiteral("UTF8"),
            QStringLiteral("pg_database.datcompatibility")
        });

        const auto info = parseCnPgCompatibility(compatRes);
        QCOMPARE(info.compatibilityMode, QStringLiteral("M"));
        QCOMPARE(info.currentDatabase, QStringLiteral("biz_m"));
        QVERIFY(info.modeSource.contains(QStringLiteral("MySQL")));

        QueryResult paramRes;
        paramRes.columns = QStringList{
            QStringLiteral("name"), QStringLiteral("setting"), QStringLiteral("unit"),
            QStringLiteral("category"), QStringLiteral("source"), QStringLiteral("short_desc")
        };
        paramRes.rows.append(QVector<QVariant>{
            QStringLiteral("sql_compatibility"), QStringLiteral("M"), QString{},
            QStringLiteral("Compatibility"), QStringLiteral("default"), QStringLiteral("SQL compatibility")
        });
        paramRes.rows.append(QVector<QVariant>{
            QStringLiteral("m_format_behavior_compat_options"), QStringLiteral("enable_modify_column"), QString{},
            QStringLiteral("Compatibility"), QStringLiteral("default"), QStringLiteral("M format behavior")
        });
        paramRes.rows.append(QVector<QVariant>{
            QStringLiteral("sql_mode"), QStringLiteral("STRICT_TRANS_TABLES"), QString{},
            QStringLiteral("Compatibility"), QStringLiteral("default"), QStringLiteral("SQL mode")
        });

        const auto parsed = parseCnPgParams(paramRes, DatabaseKind::GaussDb);
        QCOMPARE(int(parsed.size()), 3);
        QVERIFY(parsed.at(0).healthHint.contains(QStringLiteral("M")));
        QVERIFY(parsed.at(0).healthHint.contains(QStringLiteral("MySQL")));
        QVERIFY(parsed.at(1).healthHint.contains(QStringLiteral("M")));
        QVERIFY(parsed.at(2).healthHint.contains(QStringLiteral("SQL")));
    }

    void readMysqlEventAcceptsBAndMModesAndRejectsOthers() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::GaussDb;
        profile.database = QStringLiteral("biz_m");
        const auto cancel = cancellation();

        MockGaussEventDatabase db;
        for (const QString &mode : QStringList{QStringLiteral("B"), QStringLiteral("M"),
                                               QStringLiteral("b"), QStringLiteral("m")}) {
            db.compatibilityMode = mode;
            const auto def = readMysqlEvent(db, profile, {}, cancel);
            QCOMPARE(def.database, QStringLiteral("biz_m"));
            QCOMPARE(def.schema, QStringLiteral("app_m"));
            QCOMPARE(def.timeZone, QStringLiteral("UTC"));
        }

        for (const QString &mode : QStringList{QStringLiteral("A"), QStringLiteral("PG"), QStringLiteral("C")}) {
            db.compatibilityMode = mode;
            bool threwExpected = false;
            try {
                (void)readMysqlEvent(db, profile, {}, cancel);
            } catch (const std::runtime_error &e) {
                threwExpected = QString::fromUtf8(e.what()).contains(QStringLiteral("B 或 M"));
            }
            QVERIFY(threwExpected);
        }
    }
};

QTEST_MAIN(GaussDbMModeTest)
#include "gaussdb_m_mode_test.moc"
