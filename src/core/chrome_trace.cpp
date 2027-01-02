// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/chrome_trace.hpp"

#include <QCoreApplication>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QQueue>
#include <QThread>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <utility>

namespace quesail {
namespace {

constexpr int kMaxChromeTraceEvents = 2048;

std::atomic<bool> &chromeTraceEnabledFlag() {
    static std::atomic<bool> enabled{true};
    return enabled;
}

std::chrono::steady_clock::time_point processStartPoint() {
    static const auto start = std::chrono::steady_clock::now();
    return start;
}

qint64 currentThreadNumericId() {
    const auto handle = QThread::currentThreadId();
    return static_cast<qint64>(reinterpret_cast<std::uintptr_t>(handle));
}

struct ChromeTraceState {
    QMutex mutex;
    QQueue<ChromeTraceEvent> events;
    QHash<qint64, QString> threadNames;
};

ChromeTraceState &traceState() {
    static ChromeTraceState state;
    return state;
}

void registerCurrentThreadName(ChromeTraceState &state, qint64 tid) {
    if (state.threadNames.contains(tid))
        return;
    const auto *app = QCoreApplication::instance();
    const QThread *cur = QThread::currentThread();
    QString label;
    if (app && cur == app->thread()) {
        label = QStringLiteral("GUI Main Thread");
    } else if (cur && !cur->objectName().isEmpty()) {
        label = cur->objectName();
    } else {
        label = QStringLiteral("Worker %1").arg(tid & 0xffff, 0, 16);
    }
    state.threadNames.insert(tid, label);
}

QJsonObject eventToJson(const ChromeTraceEvent &ev) {
    QJsonObject obj;
    obj.insert(QStringLiteral("name"), ev.name);
    obj.insert(QStringLiteral("cat"), ev.category);
    obj.insert(QStringLiteral("ph"), QString(QLatin1Char(ev.phase)));
    obj.insert(QStringLiteral("ts"), static_cast<double>(ev.tsUs));
    if (ev.phase == 'X')
        obj.insert(QStringLiteral("dur"), static_cast<double>(qMax<qint64>(0, ev.durUs)));
    obj.insert(QStringLiteral("pid"), static_cast<double>(ev.pid));
    obj.insert(QStringLiteral("tid"), static_cast<double>(ev.tid));
    if (!ev.args.isEmpty())
        obj.insert(QStringLiteral("args"), QJsonObject::fromVariantMap(ev.args));
    return obj;
}

void appendStartupTimingEvents(const QString &report, qint64 pid, qint64 mainTid, QJsonArray &out) {
    if (report.trimmed().isEmpty())
        return;
    const QStringList lines = report.split(QLatin1Char('\n'));
    for (const QString &rawLine : lines) {
        const QString line = rawLine.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1String("Quesail ")) ||
            line.startsWith(QLatin1String("stage\t"))) {
            continue;
        }
        const QStringList cols = line.split(QLatin1Char('\t'));
        if (int(cols.size()) < 3)
            continue;
        bool okElapsed = false;
        bool okTotal = false;
        const double elapsedMs = cols.at(1).toDouble(&okElapsed);
        const double totalMs = cols.at(2).toDouble(&okTotal);
        if (!okElapsed || !okTotal)
            continue;
        const qint64 durUs = qMax<qint64>(0, static_cast<qint64>(elapsedMs * 1000.0));
        const qint64 endUs = qMax<qint64>(0, static_cast<qint64>(totalMs * 1000.0));
        const qint64 startUs = qMax<qint64>(0, endUs - durUs);
        ChromeTraceEvent ev;
        ev.name = cols.at(0);
        ev.category = QStringLiteral("startup");
        ev.phase = 'X';
        ev.tsUs = startUs;
        ev.durUs = durUs;
        ev.pid = pid;
        ev.tid = mainTid;
        out.append(eventToJson(ev));
    }
}

} // namespace

void setChromeTraceEnabled(bool enabled) {
    chromeTraceEnabledFlag().store(enabled, std::memory_order_relaxed);
}

bool isChromeTraceEnabled() {
    return chromeTraceEnabledFlag().load(std::memory_order_relaxed);
}

qint64 chromeTraceNowUs() {
    const auto now = std::chrono::steady_clock::now();
    return static_cast<qint64>(
        std::chrono::duration_cast<std::chrono::microseconds>(now - processStartPoint()).count());
}

void recordChromeTraceSpan(const QString &category,
                           const QString &name,
                           qint64 startUs,
                           qint64 durUs,
                           const QVariantMap &args) {
    if (!isChromeTraceEnabled())
        return;
    ChromeTraceEvent ev;
    ev.name = name;
    ev.category = category;
    ev.phase = 'X';
    ev.tsUs = qMax<qint64>(0, startUs);
    ev.durUs = qMax<qint64>(0, durUs);
    ev.pid = QCoreApplication::instance() ? QCoreApplication::applicationPid() : 1;
    ev.tid = currentThreadNumericId();
    ev.args = args;

    auto &state = traceState();
    QMutexLocker lock(&state.mutex);
    registerCurrentThreadName(state, ev.tid);
    if (int(state.events.size()) >= kMaxChromeTraceEvents)
        state.events.dequeue();
    state.events.enqueue(std::move(ev));
}

void recordChromeTraceInstant(const QString &category,
                              const QString &name,
                              const QVariantMap &args) {
    if (!isChromeTraceEnabled())
        return;
    ChromeTraceEvent ev;
    ev.name = name;
    ev.category = category;
    ev.phase = 'i';
    ev.tsUs = qMax<qint64>(0, chromeTraceNowUs());
    ev.durUs = 0;
    ev.pid = QCoreApplication::instance() ? QCoreApplication::applicationPid() : 1;
    ev.tid = currentThreadNumericId();
    ev.args = args;

    auto &state = traceState();
    QMutexLocker lock(&state.mutex);
    registerCurrentThreadName(state, ev.tid);
    if (int(state.events.size()) >= kMaxChromeTraceEvents)
        state.events.dequeue();
    state.events.enqueue(std::move(ev));
}

ScopedChromeTraceSpan::ScopedChromeTraceSpan(QString category, QString name, QVariantMap args)
    : category_(std::move(category)),
      name_(std::move(name)),
      args_(std::move(args)),
      active_(isChromeTraceEnabled()) {
    if (active_)
        startUs_ = chromeTraceNowUs();
}

ScopedChromeTraceSpan::~ScopedChromeTraceSpan() {
    if (!active_)
        return;
    const qint64 durUs = qMax<qint64>(0, chromeTraceNowUs() - startUs_);
    recordChromeTraceSpan(category_, name_, startUs_, durUs, args_);
}

QVector<ChromeTraceEvent> recentChromeTraceEvents(int maxEntries) {
    if (maxEntries <= 0)
        return QVector<ChromeTraceEvent>();
    auto &state = traceState();
    QMutexLocker lock(&state.mutex);
    const int count = int(state.events.size());
    const int start = qMax(0, count - maxEntries);
    QVector<ChromeTraceEvent> out;
    out.reserve(count - start);
    for (int i = start; i < count; ++i)
        out.push_back(state.events.at(i));
    return out;
}

void clearChromeTraceEvents() {
    auto &state = traceState();
    QMutexLocker lock(&state.mutex);
    state.events.clear();
    state.threadNames.clear();
}

QByteArray exportChromeTraceJson(const QString &startupTimingReport,
                                 const QVector<ChromeTraceEvent> &extraEvents) {
    const qint64 pid = QCoreApplication::instance() ? QCoreApplication::applicationPid() : 1;
    QJsonArray array;

    QJsonObject procArgs;
    procArgs.insert(QStringLiteral("name"), QStringLiteral("Quesail"));
    QJsonObject procMeta;
    procMeta.insert(QStringLiteral("name"), QStringLiteral("process_name"));
    procMeta.insert(QStringLiteral("ph"), QStringLiteral("M"));
    procMeta.insert(QStringLiteral("pid"), static_cast<double>(pid));
    procMeta.insert(QStringLiteral("tid"), 0);
    procMeta.insert(QStringLiteral("args"), procArgs);
    array.append(procMeta);

    QVector<ChromeTraceEvent> events;
    QHash<qint64, QString> threadNames;
    {
        auto &state = traceState();
        QMutexLocker lock(&state.mutex);
        events.reserve(int(state.events.size()));
        for (const auto &ev : state.events)
            events.push_back(ev);
        threadNames = state.threadNames;
    }

    qint64 mainTid = 0;
    for (auto it = threadNames.cbegin(); it != threadNames.cend(); ++it) {
        if (it.value() == QLatin1String("GUI Main Thread"))
            mainTid = it.key();
        QJsonObject args;
        args.insert(QStringLiteral("name"), it.value());
        QJsonObject meta;
        meta.insert(QStringLiteral("name"), QStringLiteral("thread_name"));
        meta.insert(QStringLiteral("ph"), QStringLiteral("M"));
        meta.insert(QStringLiteral("pid"), static_cast<double>(pid));
        meta.insert(QStringLiteral("tid"), static_cast<double>(it.key()));
        meta.insert(QStringLiteral("args"), args);
        array.append(meta);
    }

    appendStartupTimingEvents(startupTimingReport, pid, mainTid, array);

    for (const auto &ev : events)
        array.append(eventToJson(ev));
    for (const auto &ev : extraEvents)
        array.append(eventToJson(ev));

    QJsonObject root;
    root.insert(QStringLiteral("displayTimeUnit"), QStringLiteral("ms"));
    root.insert(QStringLiteral("traceEvents"), array);
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

} // namespace quesail
