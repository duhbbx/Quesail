// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "query_surface_spec.hpp"
#include "quesail/database_types.hpp"
#include "quesail/native_wire_profiles.hpp"

#include <QFile>
#include <QtTest/QtTest>

using namespace quesail;

class Batch3EnginesTest final : public QObject {
    Q_OBJECT

private slots:
    void greptimeNativeWireProfile() {
        const NativeWireProfile *profile = nativeWireProfile(DatabaseKind::GreptimeDb);
        QVERIFY(profile != nullptr);
        QCOMPARE(profile->protocol, DatabaseKind::PostgreSQL);
        QCOMPARE(profile->port, 4003);
        QCOMPARE(QString::fromLatin1(profile->key), QStringLiteral("greptimedb"));
    }

    void kvrocksIsRedisFamily() {
        QVERIFY(isRedisFamily(DatabaseKind::Kvrocks));
        QVERIFY(isCommandDatabase(DatabaseKind::Kvrocks));
    }

    void memgraphGraphJdbcAndCypherSurface() {
        QVERIFY(isGraphDatabase(DatabaseKind::Memgraph));
        QVERIFY(usesJdbcDriver(DatabaseKind::Memgraph));
        const QuerySurfaceSpec spec = querySurfaceSpec(DatabaseKind::Memgraph, false, false, false);
        QCOMPARE(spec.languageName, QStringLiteral("Cypher"));
    }

    void allBatch3KindsRoundTripAndIconsExist() {
        const DatabaseKind kBatch3Kinds[] = {
            DatabaseKind::GreptimeDb,
            DatabaseKind::Kvrocks,
            DatabaseKind::UnityCatalog,
            DatabaseKind::Memgraph,
            DatabaseKind::Supabase,
            DatabaseKind::Neon,
            DatabaseKind::PocketBase,
            DatabaseKind::GoogleSheets,
            DatabaseKind::Alertmanager,
            DatabaseKind::Grafana,
            DatabaseKind::Sentry,
            DatabaseKind::Pyroscope,
            DatabaseKind::ArgoCd,
            DatabaseKind::Apisix,
            DatabaseKind::Kong,
            DatabaseKind::Keycloak,
            DatabaseKind::XxlJob
        };

        for (int i = 0; i < int(sizeof(kBatch3Kinds) / sizeof(kBatch3Kinds[0])); ++i) {
            const DatabaseKind kind = kBatch3Kinds[i];
            const QString key = databaseKindKey(kind);
            const QString name = databaseKindName(kind);
            QVERIFY2(!key.isEmpty(), qPrintable(QStringLiteral("empty key for index %1").arg(i)));
            QVERIFY2(!name.isEmpty(), qPrintable(QStringLiteral("empty name for key %1").arg(key)));
            QCOMPARE(databaseKindFromKey(key), kind);

            const QString iconPath = QStringLiteral(":/database-icons/%1.png").arg(key);
            QVERIFY2(QFile::exists(iconPath),
                     qPrintable(QStringLiteral("missing icon resource: %1").arg(iconPath)));
        }
    }
};

QTEST_MAIN(Batch3EnginesTest)
#include "batch3_engines_test.moc"
