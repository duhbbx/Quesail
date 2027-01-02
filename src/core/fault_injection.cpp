// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/fault_injection.hpp"

#include <QElapsedTimer>
#include <QMutex>
#include <QMutexLocker>
#include <QVector>
#include <atomic>
#include <chrono>
#include <thread>

namespace quesail {

#ifdef QUESAIL_FAULT_INJECTION_ENABLED
namespace {

struct RegisteredFaultRule {
    std::uint64_t id = 0;
    FaultRule rule;
    int seenHits = 0;
    int triggeredCount = 0;
};

struct FaultRegistry {
    QMutex mutex;
    std::uint64_t nextId = 1;
    QVector<RegisteredFaultRule> rules;
};

FaultRegistry &faultRegistry() {
    static FaultRegistry registry;
    return registry;
}

std::atomic<int> &activeFaultCount() {
    static std::atomic<int> count{0};
    return count;
}

} // namespace

bool faultInjectionCompiledIn() noexcept {
    return true;
}

bool hasActiveFaultRules() noexcept {
    return activeFaultCount().load(std::memory_order_relaxed) > 0;
}

std::uint64_t registerFaultRule(const FaultRule &rule) {
    if (rule.point.trimmed().isEmpty())
        return 0;
    auto &reg = faultRegistry();
    QMutexLocker lock(&reg.mutex);
    const std::uint64_t id = reg.nextId++;
    RegisteredFaultRule entry;
    entry.id = id;
    entry.rule = rule;
    reg.rules.push_back(entry);
    activeFaultCount().store(int(reg.rules.size()), std::memory_order_relaxed);
    return id;
}

void unregisterFaultRule(std::uint64_t ruleId) {
    if (ruleId == 0)
        return;
    auto &reg = faultRegistry();
    QMutexLocker lock(&reg.mutex);
    for (int i = 0; i < int(reg.rules.size()); ++i) {
        if (reg.rules.at(i).id == ruleId) {
            reg.rules.removeAt(i);
            break;
        }
    }
    activeFaultCount().store(int(reg.rules.size()), std::memory_order_relaxed);
}

void clearAllFaultRules() {
    auto &reg = faultRegistry();
    QMutexLocker lock(&reg.mutex);
    reg.rules.clear();
    activeFaultCount().store(0, std::memory_order_relaxed);
}

FaultHit evaluateFaultPoint(const char *point, const Cancellation &cancel) {
    if (!point || !hasActiveFaultRules())
        return FaultHit();

    FaultHit hit;
    {
        auto &reg = faultRegistry();
        QMutexLocker lock(&reg.mutex);
        const QString key = QString::fromLatin1(point);
        for (int i = 0; i < int(reg.rules.size()); ++i) {
            RegisteredFaultRule &entry = reg.rules[i];
            if (entry.rule.point != key)
                continue;
            if (entry.rule.maxTriggers > 0 && entry.triggeredCount >= entry.rule.maxTriggers)
                continue;
            ++entry.seenHits;
            if (entry.seenHits <= entry.rule.skipHits)
                continue;
            ++entry.triggeredCount;
            hit.action = entry.rule.action;
            hit.errorMessage = entry.rule.errorMessage;
            hit.delayMs = entry.rule.delayMs;
            break;
        }
    }

    if (hit.action == FaultAction::DelayMs && hit.delayMs > 0) {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < hit.delayMs) {
            if (cancel && cancel->load())
                break;
            const qint64 remaining = qint64(hit.delayMs) - timer.elapsed();
            const qint64 slice = remaining > 5 ? 5 : qMax<qint64>(1, remaining);
            std::this_thread::sleep_for(std::chrono::milliseconds(slice));
        }
    } else if (hit.action == FaultAction::Cancel && cancel) {
        cancel->store(true);
    }

    return hit;
}

#else

bool faultInjectionCompiledIn() noexcept {
    return false;
}

bool hasActiveFaultRules() noexcept {
    return false;
}

std::uint64_t registerFaultRule(const FaultRule &) {
    return 0;
}

void unregisterFaultRule(std::uint64_t) {}

void clearAllFaultRules() {}

FaultHit evaluateFaultPoint(const char *, const Cancellation &) {
    return FaultHit();
}

#endif

} // namespace quesail
