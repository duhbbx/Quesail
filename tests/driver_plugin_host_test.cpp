// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors

#include "quesail/cancellation.hpp"
#include "quesail/database.hpp"
#include "quesail/driver_host_client.hpp"
#include "quesail/driver_isolation.hpp"
#include "quesail/driver_plugin_abi.hpp"
#include "quesail/driver_plugin_registry.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QtTest/QtTest>
#include <stdexcept>

using namespace quesail;

class DriverPluginHostTest : public QObject {
    Q_OBJECT

private slots:
    void lazyManifestDiscoveryDoesNotLoadPlugins() {
        auto &reg = DriverPluginRegistry::instance();
        const auto guard = qScopeGuard([&reg] { reg.clearSearchDirectories(); });
        reg.clearSearchDirectories();

#ifdef QUESAIL_DRIVER_PLUGINS_TEST_DIR
        reg.registerSearchDirectory(QString::fromUtf8(QUESAIL_DRIVER_PLUGINS_TEST_DIR));
#endif
#ifdef QUESAIL_DRIVER_PLUGINS_BUILD_DIR
        reg.registerSearchDirectory(QString::fromUtf8(QUESAIL_DRIVER_PLUGINS_BUILD_DIR));
#endif
        reg.discoverManifests();

        // Pure manifest discovery must never call dlopen() / QLibrary::load().
        QVERIFY(reg.loadedPluginIds().isEmpty());

#ifdef QUESAIL_DYNAMIC_NATIVE_DRIVERS
        QVERIFY(reg.supports(DatabaseKind::SQLite));
        const auto plugins = reg.availablePlugins();
        QStringList ids;
        for (const auto &m : plugins)
            ids.push_back(m.pluginId);
        QVERIFY2(ids.contains(QStringLiteral("quesail.driver.sqlite.sample")),
                 qPrintable(ids.join(',')));
#ifdef QUESAIL_ODBC_PLUGIN_ENABLED
        QVERIFY(ids.contains(QStringLiteral("quesail.driver.odbc")));
        QVERIFY(reg.supports(DatabaseKind::SQLServer));
#endif
#ifdef QUESAIL_REDIS_PLUGIN_ENABLED
        QVERIFY(ids.contains(QStringLiteral("quesail.driver.redis")));
        QVERIFY(reg.supports(DatabaseKind::Redis));
        QVERIFY(reg.supports(DatabaseKind::AliyunTair));
#endif
#ifdef QUESAIL_POSTGRES_PLUGIN_ENABLED
        QVERIFY(ids.contains(QStringLiteral("quesail.driver.postgres")));
        QVERIFY(reg.hasPluginId(QStringLiteral("quesail.driver.postgres")));
#endif
#ifdef QUESAIL_MYSQL_PLUGIN_ENABLED
        QVERIFY(ids.contains(QStringLiteral("quesail.driver.mysql")));
        QVERIFY(reg.hasPluginId(QStringLiteral("quesail.driver.mysql")));
#endif
#endif
    }

    void onDemandPluginLoadExecutesSqlAndUnloadsCleanly() {
#ifndef QUESAIL_DYNAMIC_NATIVE_DRIVERS
        QSKIP("QUESAIL_DYNAMIC_NATIVE_DRIVERS is OFF");
#else
        QTemporaryDir tmpDir;
        QVERIFY(tmpDir.isValid());
        const QString dbPath = tmpDir.filePath(QStringLiteral("plugin_sample.db"));

        auto &reg = DriverPluginRegistry::instance();
        const auto guard = qScopeGuard([&reg] {
            reg.unloadUnusedPlugins();
            reg.clearSearchDirectories();
        });
        reg.clearSearchDirectories();
        reg.registerSearchDirectory(QString::fromUtf8(QUESAIL_DRIVER_PLUGINS_TEST_DIR));
        reg.discoverManifests();

        QVERIFY(!reg.isPluginLoaded(QStringLiteral("quesail.driver.sqlite.sample")));

        ConnectionProfile profile;
        profile.driver = DatabaseKind::SQLite;
        profile.database = dbPath;

        QString err;
        {
            auto db = reg.createDatabase(profile, &err);
            QVERIFY2(db != nullptr, qPrintable(err));
            QVERIFY(reg.isPluginLoaded(QStringLiteral("quesail.driver.sqlite.sample")));
            QVERIFY(db->serverVersion().startsWith(QStringLiteral("sqlite-plugin-")));
            QVERIFY(db->healthy());

            const auto cancel = cancellation();
            auto res = db->execute(QStringLiteral("CREATE TABLE items(id INTEGER PRIMARY KEY, name TEXT)"), {}, cancel);
            QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
            res = db->execute(QStringLiteral("INSERT INTO items(id, name) VALUES (1, 'alpha'), (2, 'beta')"), {}, cancel);
            QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
            QCOMPARE(res.affectedRows, qint64(2));

            res = db->execute(QStringLiteral("SELECT id, name FROM items ORDER BY id"), {}, cancel);
            QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
            QCOMPARE(int(res.rows.size()), 2);
            QCOMPARE(res.rows[0][0].toLongLong(), qint64(1));
            QCOMPARE(res.rows[0][1].toString(), QStringLiteral("alpha"));
            QCOMPARE(db->tables(), QStringList{QStringLiteral("items")});

            // Cannot unload while a Database instance is alive.
            QCOMPARE(reg.unloadUnusedPlugins(), 0);
            QVERIFY(reg.isPluginLoaded(QStringLiteral("quesail.driver.sqlite.sample")));
        }

        QVERIFY(reg.unloadUnusedPlugins() >= 1);
        QVERIFY(!reg.isPluginLoaded(QStringLiteral("quesail.driver.sqlite.sample")));
#endif
    }

    void outOfProcessDriverHostExecutesSqlAndEnforcesLimits() {
#ifdef QUESAIL_DRIVER_HOST_EXECUTABLE
        const QString hostExe = QString::fromUtf8(QUESAIL_DRIVER_HOST_EXECUTABLE);
#else
        const QString hostExe = findDriverHostExecutable();
#endif
        QVERIFY2(!hostExe.isEmpty() && QFile::exists(hostExe), qPrintable(hostExe));

        auto host = std::make_shared<OutOfProcessDriverHost>(
            hostExe, QSet<DatabaseKind>{DatabaseKind::SQLite});
#ifdef QUESAIL_DRIVER_PLUGINS_BUILD_DIR
        host->setPluginSearchDirectories(QStringList{QString::fromUtf8(QUESAIL_DRIVER_PLUGINS_BUILD_DIR)});
#endif
        const DriverHostPingInfo ping = host->ping();
        QVERIFY2(ping.ok, qPrintable(ping.error));
        QVERIFY(ping.pid > 0);
        QVERIFY(ping.pid != QCoreApplication::applicationPid());
        QCOMPARE(ping.abiVersion, int(QUESAIL_DRIVER_PLUGIN_ABI_VERSION));
        QVERIFY(ping.loadedPlugins.isEmpty());

        const auto resetGuard = qScopeGuard([] { resetNativeDriverIsolationHost(); });
        registerNativeDriverIsolationHost(host);

        QTemporaryDir tmpDir;
        QVERIFY(tmpDir.isValid());
        const QString dbPath = tmpDir.filePath(QStringLiteral("oop_test.db"));
        {
            QFile seed(dbPath);
            QVERIFY(seed.open(QIODevice::WriteOnly));
        }

        ConnectionProfile profile;
        profile.driver = DatabaseKind::SQLite;
        profile.database = dbPath;

        const DriverIsolationDescriptor desc = describeDriverIsolation(profile);
        QCOMPARE(desc.effectiveMode, DriverIsolationMode::OutOfProcess);
        QVERIFY(desc.outOfProcessImplemented);
        QCOMPARE(desc.hostId, QStringLiteral("quesail-driver-host"));

        auto db = openNativeDriverWithIsolationSeam(profile, []() -> std::unique_ptr<Database> {
            return nullptr;
        });
        QVERIFY(db != nullptr);
        QVERIFY(db->healthy());

        const auto cancel = cancellation();
        auto r = db->execute(QStringLiteral("CREATE TABLE nums(id INTEGER PRIMARY KEY, label TEXT)"), {}, cancel);
        QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
        r = db->execute(
            QStringLiteral("INSERT INTO nums(id, label) VALUES (1,'a'),(2,'b'),(3,'c'),(4,'d'),(5,'e')"),
            {}, cancel);
        QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
        QCOMPARE(db->tables(), QStringList{QStringLiteral("nums")});

        QueryLimits limited;
        limited.maxRows = 2;
        limited.maxBytes = 1024 * 1024;
        r = db->execute(QStringLiteral("SELECT id, label FROM nums ORDER BY id"), limited, cancel);
        QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
        QCOMPARE(int(r.rows.size()), 2);
        QVERIFY(r.truncated);
        QCOMPARE(r.rows[0][0].toLongLong(), qint64(1));
        QCOMPARE(r.rows[1][1].toString(), QStringLiteral("b"));
    }

    void outOfProcessCrashRecoversWithoutCrashingHost() {
#ifdef QUESAIL_DRIVER_HOST_EXECUTABLE
        const QString hostExe = QString::fromUtf8(QUESAIL_DRIVER_HOST_EXECUTABLE);
#else
        const QString hostExe = findDriverHostExecutable();
#endif
        QVERIFY2(!hostExe.isEmpty() && QFile::exists(hostExe), qPrintable(hostExe));

        auto host = std::make_shared<OutOfProcessDriverHost>(
            hostExe, QSet<DatabaseKind>{DatabaseKind::SQLite});
        QMap<QString, QString> env;
        env.insert(QStringLiteral("QUESAIL_DRIVER_HOST_TEST_CRASH_ON_EXECUTE"), QStringLiteral("1"));
        host->setExtraEnvironment(env);

        QTemporaryDir tmpDir;
        QVERIFY(tmpDir.isValid());
        const QString dbPath = tmpDir.filePath(QStringLiteral("oop_crash.db"));
        {
            QFile seed(dbPath);
            QVERIFY(seed.open(QIODevice::WriteOnly));
        }

        ConnectionProfile profile;
        profile.driver = DatabaseKind::SQLite;
        profile.database = dbPath;

        auto db = host->openSession(profile, {});
        QVERIFY(db != nullptr);

        bool threw = false;
        try {
            (void)db->execute(QStringLiteral("SELECT 1"), {}, cancellation());
        } catch (const std::exception &) {
            threw = true;
        }
        QVERIFY(threw);
        QVERIFY(!db->healthy());
    }

    void odbcHookAndDriverRegistryDoNotDeadlock() {
#ifndef QUESAIL_DYNAMIC_NATIVE_DRIVERS
        QSKIP("QUESAIL_DYNAMIC_NATIVE_DRIVERS is OFF");
#else
        auto &reg = DriverPluginRegistry::instance();
        const auto guard = qScopeGuard([&reg] {
            reg.unloadUnusedPlugins();
            reg.clearSearchDirectories();
        });
        reg.clearSearchDirectories();
#ifdef QUESAIL_DRIVER_PLUGINS_BUILD_DIR
        reg.registerSearchDirectory(QString::fromUtf8(QUESAIL_DRIVER_PLUGINS_BUILD_DIR));
#endif
        reg.discoverManifests();
        (void)reg.sqlServerOdbcDriver(SqlServerOdbcDriver::Automatic);
        const auto drivers = driverRegistry();
        QVERIFY(!drivers.isEmpty());
#ifdef QUESAIL_ORACLE_PLUGIN_ENABLED
        QVERIFY(reg.hasPluginId(QStringLiteral("quesail.driver.oracle")));
        QVERIFY(!reg.isPluginLoaded(QStringLiteral("quesail.driver.oracle")));
#endif
#endif
    }

    void driverIsolationHostToggleSwitchesMode() {
        const auto guard = qScopeGuard([] { resetNativeDriverIsolationHost(); });
        resetNativeDriverIsolationHost();
        QVERIFY(!activeNativeDriverIsolationHost()->isOutOfProcess());
        registerNativeDriverIsolationHost(std::make_shared<OutOfProcessDriverHost>());
        QVERIFY(activeNativeDriverIsolationHost()->isOutOfProcess());
        resetNativeDriverIsolationHost();
        QVERIFY(!activeNativeDriverIsolationHost()->isOutOfProcess());
    }

    void pluginOwnedDatabaseForwardsDefinitionModeAndPreview() {
        struct RecordingDb final : Database {
            bool sawDefinitionExecute = false;
            bool sawDefinitionBound = false;
            bool sawPreviewExecute = false;
            bool sawPreviewBound = false;
            int releaseCount = 0;

            QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
                sawDefinitionExecute = definitionMode_;
                sawPreviewExecute = bool(preview_);
                if (!definitionMode_ && sql.contains(QLatin1Char(';')) &&
                    sql.contains(QStringLiteral("BEGIN"), Qt::CaseInsensitive)) {
                    throw std::runtime_error("每次运行一条 SQL；可选中需要运行的语句");
                }
                QueryResult r;
                r.columns = QStringList{QStringLiteral("ok")};
                r.rows.push_back({QVariant(1)});
                if (preview_)
                    preview_(r);
                return r;
            }
            QueryResult executeBound(const QString &sql, const QVector<QVariant> &,
                                     QueryLimits, const Cancellation &) override {
                sawDefinitionBound = definitionMode_;
                sawPreviewBound = bool(preview_);
                if (!definitionMode_ && sql.contains(QLatin1Char(';')) &&
                    sql.contains(QStringLiteral("BEGIN"), Qt::CaseInsensitive)) {
                    throw std::runtime_error("每次运行一条 SQL；可选中需要运行的语句");
                }
                QueryResult r;
                r.columns = QStringList{QStringLiteral("ok")};
                r.rows.push_back({QVariant(2)});
                if (preview_)
                    preview_(r);
                return r;
            }
            QStringList tables() override { return {}; }
            QString serverVersion() override { return QStringLiteral("8.4.7"); }
        };

        auto *raw = new RecordingDb;
        int released = 0;
        const auto destroy = [](void *ptr) { delete static_cast<RecordingDb *>(ptr); };
        auto wrapped = wrapPluginOwnedDatabase(raw, destroy, [&released] { ++released; });
        const auto cancel = cancellation();
        const QString procSql = QStringLiteral("CREATE PROCEDURE p() BEGIN SELECT 1; END");

        // Regular execute must NOT set definitionMode_
        bool rejected = false;
        try {
            (void)wrapped->execute(procSql, {}, cancel);
        } catch (const std::exception &) {
            rejected = true;
        }
        QVERIFY(rejected);
        QVERIFY(!raw->sawDefinitionExecute);

        // executeDefinition must forward definitionMode_ for both execute and executeBound
        const auto defRes = wrapped->executeDefinition(procSql, {}, cancel);
        QCOMPARE(defRes.rows.size(), 1);
        QVERIFY(raw->sawDefinitionExecute);
        const auto boundRes = wrapped->executeDefinition(procSql, {}, cancel, {QVariant(42)});
        QCOMPARE(boundRes.rows.size(), 1);
        QVERIFY(raw->sawDefinitionBound);

        // executeWithPreview must forward preview_ callback for both execute and executeBound
        int previewHits = 0;
        auto preview = [&previewHits](const QueryResult &) { ++previewHits; };
        (void)wrapped->executeWithPreview(QStringLiteral("SELECT 1"), nullptr, {}, cancel, preview);
        QVERIFY(raw->sawPreviewExecute);
        const QVector<QVariant> params{QVariant(7)};
        (void)wrapped->executeWithPreview(QStringLiteral("SELECT ?"), &params, {}, cancel, preview);
        QVERIFY(raw->sawPreviewBound);
        QCOMPARE(previewHits, 2);

        wrapped.reset();
        QCOMPARE(released, 1);
    }
};

QTEST_MAIN(DriverPluginHostTest)
#include "driver_plugin_host_test.moc"
