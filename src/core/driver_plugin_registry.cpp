// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/driver_plugin_registry.hpp"

#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/driver_packages.hpp"
#include "quesail/i18n.hpp"
#include "quesail/namespace_design.hpp"
#include "cassandra_tracing.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibrary>
#include <QMutex>
#include <QMutexLocker>
#include <QScopeGuard>
#include <QSet>

#include <cstring>
#include <stdexcept>
#include <vector>

namespace quesail {
namespace {

QString resolvePluginLibraryPath(const QString &manifestDir, const QString &libraryField) {
    const QString trimmed = libraryField.trimmed();
    if (trimmed.isEmpty())
        return {};
    const QFileInfo direct(trimmed);
    if (direct.isAbsolute())
        return direct.absoluteFilePath();

    const QDir dir(manifestDir);
    const QString exact = dir.filePath(trimmed);
    if (QFileInfo::exists(exact))
        return QFileInfo(exact).absoluteFilePath();

    QStringList candidates;
#if defined(Q_OS_MACOS)
    candidates << QStringLiteral("lib%1.dylib").arg(trimmed)
               << QStringLiteral("%1.dylib").arg(trimmed)
               << QStringLiteral("lib%1.so").arg(trimmed)
               << QStringLiteral("%1.so").arg(trimmed);
#elif defined(Q_OS_WIN)
    candidates << QStringLiteral("%1.dll").arg(trimmed)
               << QStringLiteral("lib%1.dll").arg(trimmed);
#else
    candidates << QStringLiteral("lib%1.so").arg(trimmed)
               << QStringLiteral("%1.so").arg(trimmed);
#endif
    for (const QString &candidate : candidates) {
        const QString full = dir.filePath(candidate);
        if (QFileInfo::exists(full))
            return QFileInfo(full).absoluteFilePath();
    }
    return QFileInfo(exact).absoluteFilePath();
}

QString utf8BufferToString(const char *buf, size_t cap) {
    if (!buf || cap == 0)
        return {};
    size_t len = 0;
    while (len < cap && buf[len] != '\0')
        ++len;
    return QString::fromUtf8(buf, int(len));
}

struct LoadedPluginRecord {
    DriverPluginManifest manifest;
    std::unique_ptr<QLibrary> library;
    const QuesailDriverPluginDescriptor *descriptor = nullptr;
};

} // namespace

struct DriverPluginRegistry::Impl {
    mutable QMutex mutex;
    QStringList customSearchDirs;
    bool autoDiscovered = false;
    std::vector<std::unique_ptr<LoadedPluginRecord>> records;
    QHash<QString, int> pluginIndexById;
    QHash<DatabaseKind, int> pluginIndexByKind;

    QStringList effectiveSearchDirsLocked() const {
        QStringList dirs;
        auto appendUnique = [&dirs](const QString &raw) {
            const QString cleaned = QDir::cleanPath(raw.trimmed());
            if (!cleaned.isEmpty() && !dirs.contains(cleaned))
                dirs.push_back(cleaned);
        };
        for (const QString &dir : customSearchDirs)
            appendUnique(dir);
        const QString userDir = driverPluginsDirectory();
        if (!userDir.isEmpty())
            appendUnique(userDir);
        const QString bundledDir = bundledDriverPluginsDirectory();
        if (!bundledDir.isEmpty())
            appendUnique(bundledDir);
        return dirs;
    }

    void discoverManifestsLocked() {
        QSet<QString> seenManifestPaths;
        for (const auto &rec : records) {
            if (!rec->manifest.manifestPath.isEmpty())
                seenManifestPaths.insert(QDir::cleanPath(rec->manifest.manifestPath));
        }

        const QStringList dirs = effectiveSearchDirsLocked();
        for (const QString &dirPath : dirs) {
            const QDir dir(dirPath);
            if (!dir.exists())
                continue;
            const QFileInfoList entries =
                dir.entryInfoList(QStringList{QStringLiteral("*.driver.json")},
                                  QDir::Files | QDir::Readable, QDir::Name);
            for (const QFileInfo &info : entries) {
                const QString canonical = QDir::cleanPath(info.absoluteFilePath());
                if (seenManifestPaths.contains(canonical))
                    continue;
                seenManifestPaths.insert(canonical);

                QFile file(canonical);
                if (!file.open(QIODevice::ReadOnly))
                    continue;
                QJsonParseError parseErr;
                const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parseErr);
                if (parseErr.error != QJsonParseError::NoError || !doc.isObject())
                    continue;
                const QJsonObject obj = doc.object();
                const int abi = obj.value(QStringLiteral("abiVersion")).toInt(0);
                if (abi != int(QUESAIL_DRIVER_PLUGIN_ABI_VERSION))
                    continue;

                const QString pluginId = obj.value(QStringLiteral("pluginId")).toString().trimmed();
                const QString libField = obj.value(QStringLiteral("library")).toString().trimmed();
                if (pluginId.isEmpty() || libField.isEmpty())
                    continue;

                if (pluginIndexById.contains(pluginId))
                    continue;

                DriverPluginManifest manifest;
                manifest.pluginId = pluginId;
                manifest.displayName = obj.value(QStringLiteral("displayName")).toString(pluginId);
                manifest.pluginVersion = obj.value(QStringLiteral("pluginVersion")).toString();
                manifest.libraryFileName = libField;
                manifest.libraryPath = resolvePluginLibraryPath(info.absolutePath(), libField);
                manifest.manifestPath = canonical;
                manifest.abiVersion = uint32_t(abi);
                manifest.enabled = obj.value(QStringLiteral("enabled")).toBool(true);

                const QJsonArray driversArr = obj.value(QStringLiteral("drivers")).toArray();
                for (int i = 0; i < int(driversArr.size()); ++i) {
                    const QString key = driversArr.at(i).toString().trimmed().toLower();
                    if (!key.isEmpty() && !manifest.driverKeys.contains(key))
                        manifest.driverKeys.push_back(key);
                }
                if (manifest.driverKeys.isEmpty())
                    continue;

                auto record = std::make_unique<LoadedPluginRecord>();
                record->manifest = manifest;
                const int idx = int(records.size());
                records.push_back(std::move(record));
                pluginIndexById.insert(pluginId, idx);
                if (manifest.enabled) {
                    for (const QString &key : manifest.driverKeys) {
                        const DatabaseKind kind = databaseKindFromKey(key);
                        if (kind != DatabaseKind::Unknown && !pluginIndexByKind.contains(kind))
                            pluginIndexByKind.insert(kind, idx);
                    }
                }
            }
        }
        autoDiscovered = true;
    }

    void ensureDiscoveredLocked() {
        if (!autoDiscovered)
            discoverManifestsLocked();
    }

    LoadedPluginRecord *ensureLoadedLocked(int index, QString *errorOut) {
        if (index < 0 || index >= int(records.size()))
            return nullptr;
        LoadedPluginRecord *rec = records[std::size_t(index)].get();
        if (!rec->manifest.enabled) {
            if (errorOut)
                *errorOut = trText(QStringLiteral("驱动插件已禁用：%1")).arg(rec->manifest.pluginId);
            return nullptr;
        }
        if (rec->descriptor && rec->library && rec->library->isLoaded())
            return rec;

        if (rec->manifest.libraryPath.isEmpty() || !QFileInfo::exists(rec->manifest.libraryPath)) {
            rec->manifest.error = trText(QStringLiteral("找不到驱动插件库文件：%1")).arg(rec->manifest.libraryPath);
            if (errorOut)
                *errorOut = rec->manifest.error;
            return nullptr;
        }

        auto lib = std::make_unique<QLibrary>(rec->manifest.libraryPath);
        // Strictly RTLD_LOCAL on Unix: never export plugin symbols globally.
        lib->setLoadHints(QLibrary::LoadHints{});
        if (!lib->load()) {
            rec->manifest.error = trText(QStringLiteral("加载驱动插件失败：%1")).arg(lib->errorString());
            if (errorOut)
                *errorOut = rec->manifest.error;
            return nullptr;
        }

        const auto sym = lib->resolve(QUESAIL_DRIVER_PLUGIN_ENTRY_SYMBOL);
        if (!sym) {
            rec->manifest.error = trText(QStringLiteral("驱动插件缺少入口符号 %1：%2"))
                                      .arg(QString::fromLatin1(QUESAIL_DRIVER_PLUGIN_ENTRY_SYMBOL),
                                           rec->manifest.pluginId);
            lib->unload();
            if (errorOut)
                *errorOut = rec->manifest.error;
            return nullptr;
        }

        const auto entryFn = reinterpret_cast<QuesailDriverPluginEntryFn>(sym);
        const QuesailDriverPluginDescriptor *desc = entryFn ? entryFn() : nullptr;
        if (!desc || desc->abiVersion != QUESAIL_DRIVER_PLUGIN_ABI_VERSION ||
            desc->structSize < sizeof(QuesailDriverPluginDescriptor) ||
            !desc->createDatabase || !desc->destroyDatabase) {
            rec->manifest.error = trText(QStringLiteral("驱动插件 ABI 不兼容：%1")).arg(rec->manifest.pluginId);
            lib->unload();
            if (errorOut)
                *errorOut = rec->manifest.error;
            return nullptr;
        }

        rec->library = std::move(lib);
        rec->descriptor = desc;
        rec->manifest.loaded = true;
        rec->manifest.error.clear();
        return rec;
    }

    void releaseInstance(const QString &pluginId) {
        QMutexLocker relLock(&mutex);
        const auto relIt = pluginIndexById.constFind(pluginId);
        if (relIt == pluginIndexById.constEnd())
            return;
        const int relIdx = relIt.value();
        if (relIdx >= 0 && relIdx < int(records.size())) {
            LoadedPluginRecord *relRec = records[std::size_t(relIdx)].get();
            if (relRec->manifest.activeInstances > 0)
                --relRec->manifest.activeInstances;
        }
    }
};

namespace {

class PluginOwnedDatabase final : public Database {
public:
    PluginOwnedDatabase(Database *raw,
                        void (*destroyFn)(void *),
                        std::function<void()> onRelease)
        : raw_(raw), destroyFn_(destroyFn), onRelease_(std::move(onRelease)) {}

    ~PluginOwnedDatabase() override {
        if (raw_ && destroyFn_) {
            destroyFn_(raw_);
            raw_ = nullptr;
        }
        if (onRelease_)
            onRelease_();
    }

    QueryResult execute(const QString &sql, QueryLimits limits, const Cancellation &cancel) override {
        if (definitionMode_)
            return raw_->executeDefinition(sql, limits, cancel);
        if (preview_)
            return raw_->executeWithPreview(sql, nullptr, limits, cancel, preview_);
        return raw_->execute(sql, limits, cancel);
    }
    BatchExecutionResult executeBatch(const QStringList &statements, const Cancellation &token) override {
        return raw_->executeBatch(statements, token);
    }
    BatchExecutionResult executePreparedBatch(const QString &sql,
                                              const QVector<QVector<QVariant>> &paramRows,
                                              const Cancellation &token) override {
        return raw_->executePreparedBatch(sql, paramRows, token);
    }
    QueryResult executeAgentRead(const QString &sql, QueryLimits limits, const Cancellation &cancel,
                                 const QVector<QVariant> &params) override {
        return raw_->executeAgentRead(sql, limits, cancel, params);
    }
    QueryResult executeBound(const QString &sql, const QVector<QVariant> &params, QueryLimits limits,
                             const Cancellation &cancel) override {
        if (definitionMode_)
            return raw_->executeDefinition(sql, limits, cancel, params);
        if (preview_)
            return raw_->executeWithPreview(sql, &params, limits, cancel, preview_);
        return raw_->executeBound(sql, params, limits, cancel);
    }
    QueryResult executeJdbcPage(const QString &sql, const QVector<QVariant> &params, int pageSize,
                                QueryLimits limits, const Cancellation &cancel) override {
        return raw_->executeJdbcPage(sql, params, pageSize, limits, cancel);
    }
    QueryResult executeJdbcWithWarnings(const QString &sql, const QVector<QVariant> &params,
                                        QueryLimits limits, const Cancellation &cancel) override {
        return raw_->executeJdbcWithWarnings(sql, params, limits, cancel);
    }
    QueryResult executeJdbcCall(const QString &sql, const QVector<JdbcCallParameter> &params,
                                QueryLimits limits, const Cancellation &cancel,
                                bool collectWarnings) override {
        return raw_->executeJdbcCall(sql, params, limits, cancel, collectWarnings);
    }
    JdbcDebugState jdbcDebug(const JdbcDebugRequest &req, const Cancellation &cancel) override {
        return raw_->jdbcDebug(req, cancel);
    }
    QueryResult readPreparedPlan(const QString &sql, QueryLimits limits,
                                 const Cancellation &cancel) override {
        return raw_->readPreparedPlan(sql, limits, cancel);
    }
    TransactionState transactionState() const override { return raw_->transactionState(); }
    bool healthy() const override { return raw_->healthy(); }
    void setAutoCommit(bool autoCommit) override { raw_->setAutoCommit(autoCommit); }
    void setJdbcSerializable(const Cancellation &cancel) override { raw_->setJdbcSerializable(cancel); }
    void setQuerySchema(const QString &schema, const Cancellation &cancel) override {
        raw_->setQuerySchema(schema, cancel);
    }
    QueryResult transaction(TransactionAction action, const Cancellation &cancel) override {
        return raw_->transaction(action, cancel);
    }
    CatalogResult nativeCatalog(const CatalogNode &node, const Cancellation &cancel) override {
        return raw_->nativeCatalog(node, cancel);
    }
    CqlPage readCqlPage(const QString &cql, const QVector<QVariant> &params, const QByteArray &state,
                        QueryLimits limits, const Cancellation &cancel) override {
        return raw_->readCqlPage(cql, params, state, limits, cancel);
    }
    void setCqlConsistency(const QString &level, const Cancellation &cancel) override {
        raw_->setCqlConsistency(level, cancel);
    }
    CqlTraceResult executeCqlTraced(const QString &cql, const QVector<QVariant> &params,
                                    QueryLimits limits, const Cancellation &cancel) override {
        return raw_->executeCqlTraced(cql, params, limits, cancel);
    }
    QueryResult jdbcMetadata(JdbcMetadata meta, const QString &schema, const QString &table,
                             QueryLimits limits, const Cancellation &cancel) override {
        return raw_->jdbcMetadata(meta, schema, table, limits, cancel);
    }
    NamespaceResult dropDb2Schema(const QString &schema, const Cancellation &cancel) override {
        return raw_->dropDb2Schema(schema, cancel);
    }
    QString readDb2SchemaDdl(const QString &schema, const Cancellation &cancel) override {
        return raw_->readDb2SchemaDdl(schema, cancel);
    }
    QString readDb2TableDdl(const QString &schema, const QString &table,
                            const Cancellation &cancel) override {
        return raw_->readDb2TableDdl(schema, table, cancel);
    }
    QueryResult irisSource(const IrisSourceRequest &req, const Cancellation &cancel) override {
        return raw_->irisSource(req, cancel);
    }
    QueryResult redisKeys(QueryLimits limits, const Cancellation &cancel) override {
        return raw_->redisKeys(limits, cancel);
    }
    QueryResult redisScan(const RedisScanRequest &req, QueryLimits limits,
                          const Cancellation &cancel) override {
        return raw_->redisScan(req, limits, cancel);
    }
    QueryResult redisOperation(const RedisOperationRequest &req, QueryLimits limits,
                               const Cancellation &cancel,
                               const std::function<void(const QueryResult &)> &preview) override {
        return raw_->redisOperation(req, limits, cancel, preview);
    }
    QueryResult redisPreview(const QByteArray &key, QueryLimits limits, const Cancellation &cancel,
                             const RedisValuePage &page) override {
        return raw_->redisPreview(key, limits, cancel, page);
    }
    void *queryTrait(DriverTraitId id) override { return raw_->queryTrait(id); }
    QStringList tables() override { return raw_->tables(); }
    QString serverVersion() override { return raw_->serverVersion(); }

private:
    Database *raw_ = nullptr;
    void (*destroyFn_)(void *) = nullptr;
    std::function<void()> onRelease_;
};

} // namespace

std::unique_ptr<Database> wrapPluginOwnedDatabase(Database *raw,
                                                  void (*destroyFn)(void *),
                                                  std::function<void()> onRelease) {
    return std::make_unique<PluginOwnedDatabase>(raw, destroyFn, std::move(onRelease));
}

DriverPluginRegistry &DriverPluginRegistry::instance() {
    static DriverPluginRegistry registry;
    return registry;
}

DriverPluginRegistry::DriverPluginRegistry() : impl_(std::make_unique<Impl>()) {}
DriverPluginRegistry::~DriverPluginRegistry() = default;

void DriverPluginRegistry::registerSearchDirectory(const QString &dirPath) {
    QMutexLocker locker(&impl_->mutex);
    const QString cleaned = QDir::cleanPath(dirPath.trimmed());
    if (!cleaned.isEmpty() && !impl_->customSearchDirs.contains(cleaned)) {
        impl_->customSearchDirs.push_back(cleaned);
        impl_->autoDiscovered = false;
    }
}

void DriverPluginRegistry::clearSearchDirectories() {
    QMutexLocker locker(&impl_->mutex);
    impl_->customSearchDirs.clear();
    // Retain any plugins that still hold active Database instances.
    std::vector<std::unique_ptr<LoadedPluginRecord>> kept;
    QHash<QString, int> newById;
    QHash<DatabaseKind, int> newByKind;
    for (auto &rec : impl_->records) {
        if (rec->manifest.activeInstances > 0) {
            const int idx = int(kept.size());
            newById.insert(rec->manifest.pluginId, idx);
            for (const QString &key : rec->manifest.driverKeys) {
                const DatabaseKind kind = databaseKindFromKey(key);
                if (kind != DatabaseKind::Unknown && !newByKind.contains(kind))
                    newByKind.insert(kind, idx);
            }
            kept.push_back(std::move(rec));
        } else if (rec->library && rec->library->isLoaded()) {
            rec->library->unload();
        }
    }
    impl_->records = std::move(kept);
    impl_->pluginIndexById = newById;
    impl_->pluginIndexByKind = newByKind;
    impl_->autoDiscovered = false;
}

void DriverPluginRegistry::discoverManifests() {
    QMutexLocker locker(&impl_->mutex);
    impl_->discoverManifestsLocked();
}

QVector<DriverPluginManifest> DriverPluginRegistry::availablePlugins() const {
    QMutexLocker locker(&impl_->mutex);
    impl_->ensureDiscoveredLocked();
    QVector<DriverPluginManifest> out;
    out.reserve(int(impl_->records.size()));
    for (const auto &rec : impl_->records)
        out.push_back(rec->manifest);
    return out;
}

QStringList DriverPluginRegistry::loadedPluginIds() const {
    QMutexLocker locker(&impl_->mutex);
    QStringList out;
    for (const auto &rec : impl_->records) {
        if (rec->manifest.loaded)
            out.push_back(rec->manifest.pluginId);
    }
    return out;
}

bool DriverPluginRegistry::supports(DatabaseKind kind) const {
    QMutexLocker locker(&impl_->mutex);
    impl_->ensureDiscoveredLocked();
    return impl_->pluginIndexByKind.contains(kind);
}

bool DriverPluginRegistry::hasPluginId(const QString &pluginId) const {
    QMutexLocker locker(&impl_->mutex);
    impl_->ensureDiscoveredLocked();
    return impl_->pluginIndexById.contains(pluginId);
}

bool DriverPluginRegistry::isPluginLoaded(const QString &pluginId) const {
    QMutexLocker locker(&impl_->mutex);
    const auto it = impl_->pluginIndexById.constFind(pluginId);
    if (it == impl_->pluginIndexById.constEnd())
        return false;
    const int idx = it.value();
    return idx >= 0 && idx < int(impl_->records.size()) && impl_->records[std::size_t(idx)]->manifest.loaded;
}

std::unique_ptr<Database> DriverPluginRegistry::createDatabase(const ConnectionProfile &profile,
                                                               QString *errorOut) {
    void *(*createFn)(const void *, char *, size_t) = nullptr;
    void (*destroyFn)(void *) = nullptr;
    QString loadedId;
    {
        QMutexLocker locker(&impl_->mutex);
        impl_->ensureDiscoveredLocked();
        const auto it = impl_->pluginIndexByKind.constFind(profile.driver);
        if (it == impl_->pluginIndexByKind.constEnd()) {
            if (errorOut)
                *errorOut = trText(QStringLiteral("未找到支持该数据库的驱动插件"));
            return nullptr;
        }

        LoadedPluginRecord *rec = impl_->ensureLoadedLocked(it.value(), errorOut);
        if (!rec || !rec->descriptor || !rec->descriptor->createDatabase || !rec->descriptor->destroyDatabase)
            return nullptr;

        createFn = rec->descriptor->createDatabase;
        destroyFn = rec->descriptor->destroyDatabase;
        loadedId = rec->manifest.pluginId;
        // Pin plugin before releasing mutex so unloadUnusedPlugins() cannot unload it mid-call.
        ++rec->manifest.activeInstances;
    }

    Impl *implPtr = impl_.get();
    char errBuf[1024]{};
    void *raw = createFn(&profile, errBuf, sizeof(errBuf));
    if (!raw) {
        implPtr->releaseInstance(loadedId);
        const QString err = utf8BufferToString(errBuf, sizeof(errBuf));
        if (errorOut)
            *errorOut = err.isEmpty() ? trText(QStringLiteral("驱动插件创建连接失败")) : err;
        return nullptr;
    }

    return wrapPluginOwnedDatabase(
        static_cast<Database *>(raw),
        destroyFn,
        [implPtr, loadedId] { implPtr->releaseInstance(loadedId); });
}

std::unique_ptr<Database> DriverPluginRegistry::createDatabaseByPluginId(
    const QString &pluginId,
    const ConnectionProfile &profile,
    QString *errorOut) {
    void *(*createFn)(const void *, char *, size_t) = nullptr;
    void (*destroyFn)(void *) = nullptr;
    QString loadedId;
    {
        QMutexLocker locker(&impl_->mutex);
        impl_->ensureDiscoveredLocked();
        const auto it = impl_->pluginIndexById.constFind(pluginId);
        if (it == impl_->pluginIndexById.constEnd()) {
            if (errorOut)
                *errorOut = trText(QStringLiteral("未找到支持该数据库的驱动插件"));
            return nullptr;
        }

        LoadedPluginRecord *rec = impl_->ensureLoadedLocked(it.value(), errorOut);
        if (!rec || !rec->descriptor || !rec->descriptor->createDatabase || !rec->descriptor->destroyDatabase)
            return nullptr;

        createFn = rec->descriptor->createDatabase;
        destroyFn = rec->descriptor->destroyDatabase;
        loadedId = rec->manifest.pluginId;
        ++rec->manifest.activeInstances;
    }

    Impl *implPtr = impl_.get();
    char errBuf[1024]{};
    void *raw = createFn(&profile, errBuf, sizeof(errBuf));
    if (!raw) {
        implPtr->releaseInstance(loadedId);
        const QString err = utf8BufferToString(errBuf, sizeof(errBuf));
        if (errorOut)
            *errorOut = err.isEmpty() ? trText(QStringLiteral("驱动插件创建连接失败")) : err;
        return nullptr;
    }

    return wrapPluginOwnedDatabase(
        static_cast<Database *>(raw),
        destroyFn,
        [implPtr, loadedId] { implPtr->releaseInstance(loadedId); });
}

bool DriverPluginRegistry::invokeHook(DatabaseKind kind,
                                      const char *hookName,
                                      const void *argPtr,
                                      QString *outValue,
                                      QString *errorOut) {
    int (*invokeFn)(const char *, const void *, char *, size_t, char *, size_t) = nullptr;
    QString loadedId;
    {
        QMutexLocker locker(&impl_->mutex);
        impl_->ensureDiscoveredLocked();
        const auto it = impl_->pluginIndexByKind.constFind(kind);
        if (it == impl_->pluginIndexByKind.constEnd()) {
            if (errorOut)
                *errorOut = trText(QStringLiteral("未找到支持该数据库的驱动插件"));
            return false;
        }

        LoadedPluginRecord *rec = impl_->ensureLoadedLocked(it.value(), errorOut);
        if (!rec || !rec->descriptor || !rec->descriptor->invokeHook || !hookName)
            return false;

        invokeFn = rec->descriptor->invokeHook;
        loadedId = rec->manifest.pluginId;
        // Pin plugin before releasing mutex so unloadUnusedPlugins() cannot unload it mid-call.
        ++rec->manifest.activeInstances;
    }

    Impl *implPtr = impl_.get();
    const auto unpin = qScopeGuard([implPtr, &loadedId] { implPtr->releaseInstance(loadedId); });

    char outBuf[1024]{};
    char errBuf[1024]{};
    const int rc = invokeFn(hookName, argPtr, outBuf, sizeof(outBuf), errBuf, sizeof(errBuf));
    if (outValue)
        *outValue = utf8BufferToString(outBuf, sizeof(outBuf));
    if (errorOut && rc == 0)
        *errorOut = utf8BufferToString(errBuf, sizeof(errBuf));
    return rc != 0;
}

bool DriverPluginRegistry::invokeHookByPluginId(const QString &pluginId,
                                                const char *hookName,
                                                const void *argPtr,
                                                QString *outValue,
                                                QString *errorOut) {
    int (*invokeFn)(const char *, const void *, char *, size_t, char *, size_t) = nullptr;
    QString loadedId;
    {
        QMutexLocker locker(&impl_->mutex);
        impl_->ensureDiscoveredLocked();
        const auto it = impl_->pluginIndexById.constFind(pluginId);
        if (it == impl_->pluginIndexById.constEnd()) {
            if (errorOut)
                *errorOut = trText(QStringLiteral("未找到支持该数据库的驱动插件"));
            return false;
        }

        LoadedPluginRecord *rec = impl_->ensureLoadedLocked(it.value(), errorOut);
        if (!rec || !rec->descriptor || !rec->descriptor->invokeHook || !hookName)
            return false;

        invokeFn = rec->descriptor->invokeHook;
        loadedId = rec->manifest.pluginId;
        ++rec->manifest.activeInstances;
    }

    Impl *implPtr = impl_.get();
    const auto unpin = qScopeGuard([implPtr, &loadedId] { implPtr->releaseInstance(loadedId); });

    char outBuf[1024]{};
    char errBuf[1024]{};
    const int rc = invokeFn(hookName, argPtr, outBuf, sizeof(outBuf), errBuf, sizeof(errBuf));
    if (outValue)
        *outValue = utf8BufferToString(outBuf, sizeof(outBuf));
    if (errorOut && rc == 0)
        *errorOut = utf8BufferToString(errBuf, sizeof(errBuf));
    return rc != 0;
}

int DriverPluginRegistry::unloadUnusedPlugins() {
    QMutexLocker locker(&impl_->mutex);
    int unloaded = 0;
    for (auto &rec : impl_->records) {
        if (rec->manifest.loaded && rec->manifest.activeInstances == 0) {
            if (rec->library && rec->library->isLoaded())
                rec->library->unload();
            rec->descriptor = nullptr;
            rec->manifest.loaded = false;
            ++unloaded;
        }
    }
    return unloaded;
}

bool DriverPluginRegistry::isDriverAvailable(DatabaseKind kind) {
    if (!supports(kind))
        return false;
    // Manifest discovery alone confirms plugin availability without eager dlopen().
    return true;
}

QString DriverPluginRegistry::sqlServerOdbcDriver(SqlServerOdbcDriver preferred) {
    const int arg = int(preferred);
    QString out;
    if (!invokeHook(DatabaseKind::SQLServer, "odbcDriverName", &arg, &out, nullptr))
        return {};
    return out;
}

void DriverPluginRegistry::changeSqlServerExpiredPassword(const ConnectionProfile &profile,
                                                          const QString &oldPassword,
                                                          const QString &newPassword) {
    const QByteArray oldUtf8 = oldPassword.toUtf8();
    const QByteArray newUtf8 = newPassword.toUtf8();
    QuesailExpiredPasswordHookArgs args{};
    args.connectionProfilePtr = &profile;
    args.oldPasswordUtf8 = oldUtf8.constData();
    args.newPasswordUtf8 = newUtf8.constData();
    QString err;
    if (!invokeHook(DatabaseKind::SQLServer, "changeExpiredPassword", &args, nullptr, &err)) {
        const QString msg = err.isEmpty()
            ? trText(QStringLiteral("此构建未包含 SQL Server ODBC 驱动。"))
            : err;
        throw std::runtime_error(msg.toUtf8().constData());
    }
}

void DriverPluginRegistry::changeMySqlExpiredPassword(const ConnectionProfile &profile,
                                                      const QString &oldPassword,
                                                      const QString &newPassword) {
    const QByteArray oldUtf8 = oldPassword.toUtf8();
    const QByteArray newUtf8 = newPassword.toUtf8();
    QuesailExpiredPasswordHookArgs args{};
    args.connectionProfilePtr = &profile;
    args.oldPasswordUtf8 = oldUtf8.constData();
    args.newPasswordUtf8 = newUtf8.constData();
    QString err;
    if (!invokeHookByPluginId(QStringLiteral("quesail.driver.mysql"),
                              "changeExpiredPassword", &args, nullptr, &err)) {
        const QString msg = err.isEmpty()
            ? trText(QStringLiteral("此构建未包含 MySQL 客户端驱动。"))
            : err;
        throw std::runtime_error(msg.toUtf8().constData());
    }
}

void DriverPluginRegistry::changeOracleExpiredPassword(const ConnectionProfile &profile,
                                                       const QString &oldPassword,
                                                       const QString &newPassword) {
    const QByteArray oldUtf8 = oldPassword.toUtf8();
    const QByteArray newUtf8 = newPassword.toUtf8();
    QuesailExpiredPasswordHookArgs args{};
    args.connectionProfilePtr = &profile;
    args.oldPasswordUtf8 = oldUtf8.constData();
    args.newPasswordUtf8 = newUtf8.constData();
    QString err;
    if (!invokeHookByPluginId(QStringLiteral("quesail.driver.oracle"),
                              "changeExpiredPassword", &args, nullptr, &err)) {
        const QString msg = err.isEmpty()
            ? trText(QStringLiteral("此构建未包含 Oracle 客户端驱动。"))
            : err;
        throw std::runtime_error(msg.toUtf8().constData());
    }
}

} // namespace quesail
