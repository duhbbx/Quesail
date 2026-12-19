#include "ui_preferences_cache.hpp"

#include <QCoreApplication>
#include <QMetaObject>
#include <QRunnable>
#include <QSettings>
#include <QThread>

namespace quesail::ui {

namespace {
void applyBatchToSettings(const QHash<QString, QVariant> &writes, const QSet<QString> &removals) {
    if (writes.isEmpty() && removals.isEmpty())
        return;
    QSettings settings;
    for (const QString &key : removals)
        settings.remove(key);
    for (auto it = writes.cbegin(); it != writes.cend(); ++it)
        settings.setValue(it.key(), it.value());
    settings.sync();
}
} // namespace

UiPreferencesCache &UiPreferencesCache::instance() {
    static UiPreferencesCache cache;
    if (!cache.quitHooked_) {
        if (auto *app = QCoreApplication::instance()) {
            cache.quitHooked_ = true;
            QObject::connect(app, &QCoreApplication::aboutToQuit, &cache, &UiPreferencesCache::flushSync);
        }
    }
    return cache;
}

UiPreferencesCache::UiPreferencesCache(QObject *parent) : QObject(parent) {
    pool_.setMaxThreadCount(1);
    pool_.setExpiryTimeout(-1);
    flushTimer_.setSingleShot(true);
    flushTimer_.setInterval(200);
    connect(&flushTimer_, &QTimer::timeout, this, &UiPreferencesCache::dispatchAsyncFlush);
}

UiPreferencesCache::~UiPreferencesCache() {
    flushSync();
}

QVariant UiPreferencesCache::value(const QString &key, const QVariant &defaultValue) {
    {
        QMutexLocker locker(&mutex_);
        const auto it = cache_.constFind(key);
        if (it != cache_.cend())
            return it.value().isValid() ? it.value() : defaultValue;
        if (pendingRemovals_.contains(key))
            return defaultValue;
    }
    QSettings settings;
    const QVariant loaded = settings.value(key);
    {
        QMutexLocker locker(&mutex_);
        if (!cache_.contains(key) && !pendingRemovals_.contains(key))
            cache_.insert(key, loaded);
        const auto it = cache_.constFind(key);
        if (it != cache_.cend())
            return it.value().isValid() ? it.value() : defaultValue;
    }
    return defaultValue;
}

void UiPreferencesCache::setValue(const QString &key, const QVariant &val) {
    {
        QMutexLocker locker(&mutex_);
        const auto it = cache_.constFind(key);
        if (it != cache_.cend() && it.value() == val && !pendingRemovals_.contains(key))
            return;
        cache_.insert(key, val);
        pendingRemovals_.remove(key);
        pendingWrites_.insert(key, val);
    }
    scheduleFlush();
}

void UiPreferencesCache::remove(const QString &key) {
    {
        QMutexLocker locker(&mutex_);
        cache_.remove(key);
        pendingWrites_.remove(key);
        pendingRemovals_.insert(key);
    }
    scheduleFlush();
}

void UiPreferencesCache::invalidate(const QString &key) {
    QMutexLocker locker(&mutex_);
    if (key.isEmpty())
        cache_.clear();
    else
        cache_.remove(key);
}

void UiPreferencesCache::scheduleFlush() {
    if (QThread::currentThread() == thread()) {
        if (!flushTimer_.isActive())
            flushTimer_.start();
        return;
    }
    QMetaObject::invokeMethod(this, [this] {
        if (!flushTimer_.isActive())
            flushTimer_.start();
    }, Qt::QueuedConnection);
}

void UiPreferencesCache::dispatchAsyncFlush() {
    QHash<QString, QVariant> writes;
    QSet<QString> removals;
    {
        QMutexLocker locker(&mutex_);
        if (pendingWrites_.isEmpty() && pendingRemovals_.isEmpty())
            return;
        writes.swap(pendingWrites_);
        removals.swap(pendingRemovals_);
    }
    pool_.start(QRunnable::create([writes = std::move(writes), removals = std::move(removals)] {
        applyBatchToSettings(writes, removals);
    }));
}

void UiPreferencesCache::flushSync() {
    if (QThread::currentThread() == thread())
        flushTimer_.stop();
    pool_.waitForDone();
    QHash<QString, QVariant> writes;
    QSet<QString> removals;
    {
        QMutexLocker locker(&mutex_);
        writes.swap(pendingWrites_);
        removals.swap(pendingRemovals_);
    }
    applyBatchToSettings(writes, removals);
}

} // namespace quesail::ui
