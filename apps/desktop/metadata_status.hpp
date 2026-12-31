// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QString>

enum class MetadataAvailabilityState {
    Unknown,
    Ready,
    Fallback,
    Loading,
    Disconnected,
    ScopeMissing,
    PausedInTransaction,
    AuthBlocked,
    BackoffError,
    DisabledOrBusy
};

struct MetadataAvailabilityInfo {
    MetadataAvailabilityState state = MetadataAvailabilityState::Unknown;
    QString scopeLabel;
    QString shortLabel;
    QString completionHint;
    QString tooltip;
    QString diagnosticReport;
    bool canForceRefresh = false;
    bool isAttention = false;

    bool operator==(const MetadataAvailabilityInfo &o) const {
        return state == o.state &&
               scopeLabel == o.scopeLabel &&
               shortLabel == o.shortLabel &&
               completionHint == o.completionHint &&
               tooltip == o.tooltip &&
               diagnosticReport == o.diagnosticReport &&
               canForceRefresh == o.canForceRefresh &&
               isAttention == o.isAttention;
    }
    bool operator!=(const MetadataAvailabilityInfo &o) const {
        return !(*this == o);
    }
};
