#pragma once

#include "background_job.hpp"

#include <QPointer>
#include <memory>
#include <optional>
#include <utility>

template <class Work, class Done>
void runDatabaseJob(QObject *owner, Work work, Done done) {
    struct Result {
        std::optional<std::invoke_result_t<Work>> value;
        QString error;
    };
    auto result = std::make_shared<Result>();
    const QPointer<QObject> guard(owner);
    auto *thread = quesail::ui::createGuardedThread(
        "database-job",
        [result, work = std::move(work)]() mutable { result->value = work(); },
        [result](const QString &err) { result->error = err; });
    QObject::connect(thread, &QThread::finished, owner, [guard, result, done = std::move(done)]() mutable {
        if (!guard)
            return;
        done(std::move(result->value), result->error);
    });
    QObject::connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}
