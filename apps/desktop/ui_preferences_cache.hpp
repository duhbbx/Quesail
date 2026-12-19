#pragma once

#include <QHash>
#include <QMutex>
#include <QObject>
#include <QSet>
#include <QString>
#include <QThreadPool>
#include <QTimer>
#include <QVariant>

namespace quesail::ui {

class UiPreferencesCache final : public QObject {
    Q_OBJECT
public:
    static UiPreferencesCache &instance();

    QVariant value(const QString &key, const QVariant &defaultValue = {});
    void setValue(const QString &key, const QVariant &val);
    void remove(const QString &key);
    void invalidate(const QString &key = {});
    void flushSync();

private:
    explicit UiPreferencesCache(QObject *parent = nullptr);
    ~UiPreferencesCache() override;

    void scheduleFlush();
    void dispatchAsyncFlush();

    QMutex mutex_;
    QHash<QString, QVariant> cache_;
    QHash<QString, QVariant> pendingWrites_;
    QSet<QString> pendingRemovals_;
    QTimer flushTimer_;
    QThreadPool pool_;
    bool quitHooked_ = false;
};

} // namespace quesail::ui
