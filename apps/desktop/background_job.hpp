#pragma once

#include "quesail/app_logger.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql/compiler/worker_stack.hpp"

#include <QCoreApplication>
#include <QMetaObject>
#include <QPointer>
#include <QRunnable>
#include <QThread>
#include <QThreadPool>

#include <exception>
#include <type_traits>
#include <utility>

namespace quesail::ui {

template <typename WorkFn, typename ErrorFn>
inline void safeRunWorker(const char *category, WorkFn &&work, ErrorFn &&onError) noexcept {
    const QString logCategory = category ? QString::fromLatin1(category) : QStringLiteral("worker");
    try {
        work();
    } catch (const std::exception &error) {
        const QString what = QString::fromUtf8(error.what());
        const QString message = what.isEmpty() ? quesail::trText(QStringLiteral("未知内部异常")) : what;
        quesail::logMessage(quesail::LogLevel::Error, logCategory,
                            QStringLiteral("Background worker caught std::exception: ") + message);
        onError(message);
    } catch (...) {
        const QString message = quesail::trText(QStringLiteral("未知内部异常"));
        quesail::logMessage(quesail::LogLevel::Error, logCategory,
                            QStringLiteral("Background worker caught unknown non-std exception"));
        onError(message);
    }
}

template <typename WorkFn, typename ErrorFn>
inline QThread *createGuardedThread(const char *category, WorkFn &&work, ErrorFn &&onError) {
    auto *thread = QThread::create(
        [category, work = std::forward<WorkFn>(work), onError = std::forward<ErrorFn>(onError)]() mutable {
            safeRunWorker(category, std::move(work), std::move(onError));
        });
    thread->setStackSize(quesail::sql::compiler::workerStackBytes);
    return thread;
}

template <typename WorkFn>
inline QThread *createGuardedThread(const char *category, WorkFn &&work) {
    return createGuardedThread(category, std::forward<WorkFn>(work), [](const QString &) {});
}

template <typename Fn>
class GuardedRunnable final : public QRunnable {
public:
    GuardedRunnable(const char *category, Fn fn)
        : category_(category), fn_(std::move(fn)) {
        setAutoDelete(true);
    }

    void run() override {
        safeRunWorker(category_, std::move(fn_), [](const QString &) {});
    }

private:
    const char *category_ = "worker";
    Fn fn_;
};

template <typename Fn>
inline void startGuardedRunnable(QThreadPool *pool, const char *category, Fn &&fn) {
    QThreadPool *targetPool = pool ? pool : QThreadPool::globalInstance();
    if (!targetPool)
        return;
    targetPool->start(new GuardedRunnable<std::decay_t<Fn>>(category, std::forward<Fn>(fn)));
}

template <typename Obj, typename Fn>
inline void postToGui(const QPointer<Obj> &target, Fn &&fn) {
    if (!target)
        return;
    QCoreApplication *app = QCoreApplication::instance();
    QObject *receiver = app ? static_cast<QObject *>(app) : static_cast<QObject *>(target.data());
    QMetaObject::invokeMethod(
        receiver,
        [target, fn = std::forward<Fn>(fn)]() mutable {
            if (!target)
                return;
            fn();
        },
        Qt::QueuedConnection);
}

} // namespace quesail::ui
