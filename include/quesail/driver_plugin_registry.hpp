// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/connection_options.hpp"
#include "quesail/database_types.hpp"
#include "quesail/driver_plugin_abi.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QStringList>
#include <QVector>
#include <cstdint>
#include <functional>
#include <memory>

namespace quesail {

class Database;

struct DriverPluginManifest {
    QString pluginId;
    QString displayName;
    QString pluginVersion;
    QString libraryFileName;
    QString libraryPath;
    QString manifestPath;
    QStringList driverKeys;
    uint32_t abiVersion = 0;
    bool enabled = true;
    bool loaded = false;
    int activeInstances = 0;
    QString error;
};

class DriverPluginRegistry {
public:
    static DriverPluginRegistry &instance();

    void registerSearchDirectory(const QString &dirPath);
    void clearSearchDirectories();

    // Scans *.driver.json manifests only. Never calls QLibrary::load() / dlopen().
    void discoverManifests();

    QVector<DriverPluginManifest> availablePlugins() const;
    QStringList loadedPluginIds() const;
    bool supports(DatabaseKind kind) const;
    bool hasPluginId(const QString &pluginId) const;
    bool isPluginLoaded(const QString &pluginId) const;

    // Loads the matching plugin lazily on first call and returns a Database
    // wrapper that destroys the underlying instance inside the plugin module.
    std::unique_ptr<Database> createDatabase(const ConnectionProfile &profile,
                                             QString *errorOut = nullptr);
    std::unique_ptr<Database> createDatabaseByPluginId(const QString &pluginId,
                                                       const ConnectionProfile &profile,
                                                       QString *errorOut = nullptr);

    // Loads the matching plugin lazily and invokes an optional C ABI hook.
    bool invokeHook(DatabaseKind kind,
                    const char *hookName,
                    const void *argPtr,
                    QString *outValue = nullptr,
                    QString *errorOut = nullptr);
    bool invokeHookByPluginId(const QString &pluginId,
                              const char *hookName,
                              const void *argPtr,
                              QString *outValue = nullptr,
                              QString *errorOut = nullptr);

    // Unloads any loaded plugins with zero active Database instances.
    int unloadUnusedPlugins();

    // Convenience queries backed by manifests/hooks.
    bool isDriverAvailable(DatabaseKind kind);
    QString sqlServerOdbcDriver(SqlServerOdbcDriver preferred);
    void changeSqlServerExpiredPassword(const ConnectionProfile &profile,
                                        const QString &oldPassword,
                                        const QString &newPassword);
    void changeMySqlExpiredPassword(const ConnectionProfile &profile,
                                    const QString &oldPassword,
                                    const QString &newPassword);
    void changeOracleExpiredPassword(const ConnectionProfile &profile,
                                     const QString &oldPassword,
                                     const QString &newPassword);

private:
    DriverPluginRegistry();
    ~DriverPluginRegistry();
    DriverPluginRegistry(const DriverPluginRegistry &) = delete;
    DriverPluginRegistry &operator=(const DriverPluginRegistry &) = delete;

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

std::unique_ptr<Database> wrapPluginOwnedDatabase(Database *raw,
                                                  void (*destroyFn)(void *),
                                                  std::function<void()> onRelease = {});

} // namespace quesail
