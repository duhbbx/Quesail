#include "quesail/background_tasks.hpp"
#include "background_task_store_internal.hpp"
#include "quesail/i18n.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QRunnable>
#include <QScopedValueRollback>
#include <algorithm>
#include <QSet>
#include <QUuid>

namespace quesail {
namespace {
constexpr int workerCount = 2;
constexpr int activeLimit = 32;
constexpr int historyLimit = 500;

QString outputKey(const QString& path) {
    if (path.isEmpty()) return {};
    const QFileInfo file(path);
    auto key = file.canonicalFilePath();
    if (key.isEmpty()) {
        auto parent = QFileInfo(file.absolutePath()).canonicalFilePath();
        if (parent.isEmpty()) parent = file.absolutePath();
        key = QDir(parent).filePath(file.fileName());
    }
#ifdef Q_OS_WIN
    key = key.toCaseFolded();
#endif
    return QDir::cleanPath(key);
}
}

QString backgroundTaskStorePath(const QString& directory) {
    return QDir(directory).filePath(QStringLiteral("background_tasks.sqlite"));
}

BackgroundTasks::BackgroundTasks(QObject* parent, const QString& storePath)
    : QObject(parent), storePath_(storePath) {
    setObjectName("backgroundTasks");
    pool_.setMaxThreadCount(workerCount);
    if (!storePath_.isEmpty()) {
        for (auto& info : loadPersistedTasks(storePath_, historyLimit)) {
            const auto id = info.id;
            Entry entry;
            entry.outputKey = outputKey(info.spec.output);
            entry.info = std::move(info);
            entries_.insert(id, std::move(entry));
            order_ << id;
        }
    }
}

BackgroundTasks::~BackgroundTasks() {
    for (const auto& entry : entries_)
        if (entry.info.active()) entry.token->store(true);
    pool_.waitForDone();
}

QString BackgroundTasks::submit(TaskSpec spec, Work work, QString* rejection) {
    const auto reject = [&](const QString& reason) {
        if (rejection) *rejection = reason;
        return QString{};
    };
    if (!work || spec.title.isEmpty()) return reject("任务定义不完整");
    if (activeCount() >= activeLimit) return reject("待处理任务过多，请等待已有任务完成");
    const auto output = outputKey(spec.output);
    if (!output.isEmpty())
        for (const auto& entry : entries_)
            if (entry.info.active() && entry.outputKey == output)
                return reject("已有任务正在使用这个输出路径");

    Entry entry;
    entry.info.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    entry.info.spec = std::move(spec);
    entry.info.submittedAt = QDateTime::currentDateTime();
    entry.work = std::move(work);
    entry.token = cancellation();
    entry.outputKey = output;
    const auto id = entry.info.id;
    const auto snapshot = entry.info;
    entries_.insert(id, std::move(entry));
    order_ << id;
    trimHistory();
    if (!storePath_.isEmpty()) upsertPersistedTask(storePath_, snapshot, historyLimit);
    emit changed(id);
    schedule();
    return id;
}

const TaskInfo* BackgroundTasks::info(const QString& id) const {
    const auto found = entries_.constFind(id);
    return found == entries_.cend() ? nullptr : &found->info;
}

QVector<TaskInfo> BackgroundTasks::history() const {
    QVector<TaskInfo> result;
    result.reserve(order_.size());
    for (auto it = order_.crbegin(); it != order_.crend(); ++it)
        if (const auto* task = info(*it)) result << *task;
    return result;
}

int BackgroundTasks::activeCount() const {
    int count = 0;
    for (const auto& entry : entries_)
        if (entry.info.active()) ++count;
    return count;
}

bool BackgroundTasks::cancel(const QString& id) {
    auto found = entries_.find(id);
    if (found == entries_.end() || !found->info.active() || found->info.state == TaskState::Cancelling)
        return false;
    found->token->store(true);
    if (found->info.state == TaskState::Queued) {
        TaskResult result;
        result.cancelled = true;
        result.detail = "任务已取消";
        complete(id, std::move(result));
    } else {
        found->info.state = TaskState::Cancelling;
        if (!storePath_.isEmpty()) upsertPersistedTask(storePath_, found->info, historyLimit);
        emit changed(id);
    }
    return true;
}

void BackgroundTasks::schedule() {
    if (scheduling_) return;
    const QScopedValueRollback<bool> guard(scheduling_, true);
    while (running_ < workerCount) {
        QSet<QString> resources;
        for (const auto& entry : entries_)
            if ((entry.info.state == TaskState::Running || entry.info.state == TaskState::Cancelling) &&
                !entry.info.spec.resource.isEmpty())
                resources.insert(entry.info.spec.resource);

        const auto next = std::find_if(order_.cbegin(), order_.cend(), [&](const QString& candidate) {
            const auto* item = info(candidate);
            return item && item->state == TaskState::Queued && !resources.contains(item->spec.resource);
        });
        if (next == order_.cend()) return;
        const auto id = *next;
        auto entry = entries_.find(id);
        entry->info.state = TaskState::Running;
        ++running_;
        auto token = entry->token;
        auto work = std::move(entry->work);
        pool_.start(QRunnable::create([this, id, token, work = std::move(work)] {
            QElapsedTimer updates;
            QString phase;
            int lastStage = 0;
            int lastPercent = -1;
            const auto report = [this, id, &updates, &phase, &lastStage, &lastPercent](const TaskProgress& progress) {
                const bool stageChanged = progress.stageIndex != lastStage || progress.percentOverride != lastPercent;
                if (updates.isValid() && updates.elapsed() < 200 && progress.phase == phase && !stageChanged &&
                    (progress.total <= 0 || progress.done < progress.total)) return;
                updates.start();
                phase = progress.phase;
                lastStage = progress.stageIndex;
                lastPercent = progress.percentOverride;
                QMetaObject::invokeMethod(this, [this, id, progress] {
                    auto item = entries_.find(id);
                    if (item == entries_.end() || !item->info.active()) return;
                    item->info.progress = progress;
                    emit changed(id);
                }, Qt::QueuedConnection);
            };
            TaskResult result;
            try {
                result = work({token, report});
            } catch (const std::exception& error) {
                result.error = QString::fromUtf8(error.what());
                result.cancelled = token->load();
            } catch (...) {
                result.error = "后台任务遇到未知错误";
            }
            QMetaObject::invokeMethod(this, [this, id, result = std::move(result)]() mutable {
                complete(id, std::move(result));
            }, Qt::QueuedConnection);
        }));
        emit changed(id);
    }
}

void BackgroundTasks::complete(const QString& id, TaskResult result) {
    auto item = entries_.find(id);
    if (item == entries_.end() || !item->info.active()) return;
    if (item->info.state != TaskState::Queued && !item->external) --running_;
    item->work = {};
    auto& info = item->info;
    info.finishedAt = QDateTime::currentDateTime();
    info.state = result.cancelled ? TaskState::Cancelled : !result.error.isEmpty() ?
        TaskState::Failed : TaskState::Succeeded;
    info.detail = result.detail;
    info.error = result.error;
    info.failedSqlExport = result.failedSqlExport;
    if (!result.originPayloadJson.isEmpty())
        info.spec.originPayloadJson = result.originPayloadJson;
    if (!result.artifacts.isEmpty()) {
        info.artifacts = result.artifacts;
    } else if (info.state == TaskState::Succeeded && !info.spec.output.isEmpty() && QFileInfo::exists(info.spec.output)) {
        info.artifacts << QFileInfo(info.spec.output).absoluteFilePath();
    }
    if (!storePath_.isEmpty()) upsertPersistedTask(storePath_, info, historyLimit);
    emit finished(id, result);
    emit changed(id);
    trimHistory();
    if (!item->external) schedule();
}

bool BackgroundTasks::removeTask(const QString& id) {
    return removeTasks({id}) > 0;
}

int BackgroundTasks::removeTasks(const QStringList& ids) {
    QStringList removed;
    for (const auto& id : ids) {
        const auto* task = info(id);
        if (!task || task->active()) continue;
        entries_.remove(id);
        order_.removeAll(id);
        removed << id;
    }
    if (removed.isEmpty()) return 0;
    if (!storePath_.isEmpty()) removePersistedTasks(storePath_, removed);
    emit changed({});
    return int(removed.size());
}

void BackgroundTasks::clearFinished() {
    for (int i = int(order_.size()) - 1; i >= 0; --i)
        if (const auto* task = info(order_[i]); task && !task->active()) entries_.remove(order_.takeAt(i));
    if (!storePath_.isEmpty()) clearFinishedPersistedTasks(storePath_);
    emit changed({});
}

QString BackgroundTasks::trackExternal(TaskSpec spec, Cancellation cancelToken) {
    if (spec.title.trimmed().isEmpty()) return {};
    Entry entry;
    entry.info.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    entry.info.spec = std::move(spec);
    entry.info.state = TaskState::Running;
    entry.info.submittedAt = QDateTime::currentDateTime();
    entry.token = cancelToken ? std::move(cancelToken) : cancellation();
    entry.outputKey = outputKey(entry.info.spec.output);
    entry.external = true;
    const auto id = entry.info.id;
    const auto snapshot = entry.info;
    entries_.insert(id, std::move(entry));
    order_ << id;
    trimHistory();
    if (!storePath_.isEmpty()) upsertPersistedTask(storePath_, snapshot, historyLimit);
    emit changed(id);
    return id;
}

void BackgroundTasks::updateExternalProgress(const QString& id, const TaskProgress& progress) {
    auto item = entries_.find(id);
    if (item == entries_.end() || !item->info.active()) return;
    item->info.progress = progress;
    emit changed(id);
}

void BackgroundTasks::finishExternal(const QString& id, TaskResult result) {
    complete(id, std::move(result));
}

void BackgroundTasks::trimHistory() {
    for (int i = 0; i < order_.size() && order_.size() > historyLimit;) {
        const auto* task = info(order_[i]);
        if (task && !task->active()) entries_.remove(order_.takeAt(i));
        else ++i;
    }
}

QVector<RunawayTaskAlert> detectRunawayBackgroundTasks(const QVector<TaskInfo>& tasks,
                                                       const QDateTime& nowUtc,
                                                       qint64 runningThresholdMs,
                                                       qint64 cancellingGraceMs) {
    QVector<RunawayTaskAlert> alerts;
    if (!nowUtc.isValid())
        return alerts;
    const qint64 runCap = qMax<qint64>(1000, runningThresholdMs);
    const qint64 cancelCap = qMax<qint64>(500, cancellingGraceMs);

    for (const TaskInfo& task : tasks) {
        if (!task.active() || !task.submittedAt.isValid())
            continue;
        const qint64 elapsedMs = task.submittedAt.msecsTo(nowUtc);
        if (elapsedMs < 0)
            continue;
        if (task.state == TaskState::Cancelling && elapsedMs >= cancelCap) {
            alerts.push_back({task.id, task.spec.title, elapsedMs, true});
        } else if (task.state == TaskState::Running && elapsedMs >= runCap) {
            alerts.push_back({task.id, task.spec.title, elapsedMs, false});
        }
    }
    return alerts;
}

bool shouldReuseOpenCursorForNextPage(bool cursorOpen,
                                      bool queryTextUnchanged,
                                      bool connectionHealthy,
                                      qint64 fetchedRowsSoFar,
                                      qint64 maxCursorRows) {
    const qint64 rowCap = qMax<qint64>(1, maxCursorRows);
    return cursorOpen && queryTextUnchanged && connectionHealthy &&
           fetchedRowsSoFar >= 0 && fetchedRowsSoFar < rowCap;
}

bool shouldShowErrorDialogMessage(const QString& errorText) {
    return !errorText.trimmed().isEmpty();
}

bool shouldClearLoadingSpinnerAfterTimeout(bool isLoading,
                                           bool timedOut,
                                           bool cancelled,
                                           bool finished) {
    if (!isLoading)
        return false;
    return timedOut || cancelled || finished;
}

WatchdogTimeoutDecision evaluateOperationWatchdogTimeout(const QString& operationKind,
                                                         qint64 elapsedSeconds,
                                                         qint64 limitSeconds) {
    WatchdogTimeoutDecision dec;
    const qint64 effectiveLimit = qMax<qint64>(10, limitSeconds);
    if (elapsedSeconds >= effectiveLimit) {
        dec.timedOut = true;
        dec.shouldAutoCancel = true;
        const QString op = operationKind.trimmed().isEmpty() ? QStringLiteral("后台操作") : operationKind.trimmed();
        dec.message = quesail::trText(QStringLiteral("%1 已运行 %2 秒并超过预设超时阈值（%3 秒），已自动触发中止。"))
            .arg(op).arg(elapsedSeconds).arg(effectiveLimit);
    }
    return dec;
}

QString formatElapsedDuration(qint64 elapsedMs, bool liveTick) {
    const qint64 ms = qMax<qint64>(0, elapsedMs);
    if (liveTick) {
        const qint64 totalSec = ms / 1000;
        if (totalSec < 60)
            return quesail::trText(QStringLiteral("%1 秒")).arg(totalSec);
        if (totalSec < 3600)
            return quesail::trText(QStringLiteral("%1 分 %2 秒")).arg(totalSec / 60).arg(totalSec % 60);
        if (totalSec < 86400)
            return quesail::trText(QStringLiteral("%1 小时 %2 分 %3 秒"))
                .arg(totalSec / 3600).arg((totalSec % 3600) / 60).arg(totalSec % 60);
        return quesail::trText(QStringLiteral("%1 天 %2 小时 %3 分"))
            .arg(totalSec / 86400).arg((totalSec % 86400) / 3600).arg((totalSec % 3600) / 60);
    }
    if (ms < 1000)
        return QStringLiteral("%1 ms").arg(ms);
    if (ms < 59950)
        return quesail::trText(QStringLiteral("%1 秒")).arg(QString::number(double(ms) / 1000.0, 'f', 1));
    const qint64 totalSec = (ms + 500) / 1000;
    if (totalSec < 3600)
        return quesail::trText(QStringLiteral("%1 分 %2 秒")).arg(totalSec / 60).arg(totalSec % 60);
    if (totalSec < 86400)
        return quesail::trText(QStringLiteral("%1 小时 %2 分 %3 秒"))
            .arg(totalSec / 3600).arg((totalSec % 3600) / 60).arg(totalSec % 60);
    return quesail::trText(QStringLiteral("%1 天 %2 小时 %3 分"))
        .arg(totalSec / 86400).arg((totalSec % 86400) / 3600).arg((totalSec % 3600) / 60);
}

}
