// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"

#include <QString>
#include <cstdint>

namespace quesail {

enum class FaultAction {
    None,
    FailWithError,
    DelayMs,
    Cancel,
    ReturnBusy
};

struct FaultRule {
    QString point;
    FaultAction action = FaultAction::FailWithError;
    QString errorMessage;
    int delayMs = 0;
    int skipHits = 0;
    int maxTriggers = 1;
};

struct FaultHit {
    FaultAction action = FaultAction::None;
    QString errorMessage;
    int delayMs = 0;
    bool triggered() const { return action != FaultAction::None; }
};

bool faultInjectionCompiledIn() noexcept;
bool hasActiveFaultRules() noexcept;

std::uint64_t registerFaultRule(const FaultRule &rule);
void unregisterFaultRule(std::uint64_t ruleId);
void clearAllFaultRules();

FaultHit evaluateFaultPoint(const char *point, const Cancellation &cancel = Cancellation());

class ScopedFaultRule final {
public:
    explicit ScopedFaultRule(const FaultRule &rule) : id_(registerFaultRule(rule)) {}
    ~ScopedFaultRule() {
        if (id_ != 0)
            unregisterFaultRule(id_);
    }
    ScopedFaultRule(const ScopedFaultRule &) = delete;
    ScopedFaultRule &operator=(const ScopedFaultRule &) = delete;

private:
    std::uint64_t id_ = 0;
};

} // namespace quesail
