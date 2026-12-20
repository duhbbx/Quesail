// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

/*
 * Native High-Risk Driver Isolation Seam (INTERFACE ONLY).
 *
 * Out-of-process execution for native C/C++/ODBC/OCI database drivers is NOT
 * enabled yet. The default host always runs drivers strictly in-process and must
 * not spawn child worker processes. Future builds may register an external IPC
 * host implementing NativeDriverIsolationHost without altering callers.
 */

#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <functional>
#include <memory>

namespace quesail {

class Database;

enum class DriverIsolationMode {
    InProcess = 0,
    OutOfProcessReserved = 1,
};

enum class DriverCrashRisk {
    Low = 0,
    Moderate = 1,
    HighNativeLibrary = 2,
};

struct DriverIsolationDescriptor {
    DatabaseKind driver = DatabaseKind::Unknown;
    DriverCrashRisk risk = DriverCrashRisk::Low;
    DriverIsolationMode effectiveMode = DriverIsolationMode::InProcess;
    bool outOfProcessImplemented = false;
    QString hostId;
    QString policyNote;
};

class NativeDriverIsolationHost {
public:
    virtual ~NativeDriverIsolationHost() = default;
    virtual QString hostId() const = 0;
    virtual bool supports(DatabaseKind kind) const = 0;
    virtual bool isOutOfProcess() const = 0;
    virtual std::unique_ptr<Database> openSession(
        const ConnectionProfile &profile,
        const std::function<std::unique_ptr<Database>()> &inProcessFactory) = 0;
};

DriverCrashRisk classifyNativeDriverRisk(DatabaseKind kind) noexcept;
DriverIsolationDescriptor describeDriverIsolation(const ConnectionProfile &profile) noexcept;

std::shared_ptr<NativeDriverIsolationHost> activeNativeDriverIsolationHost();
void registerNativeDriverIsolationHost(std::shared_ptr<NativeDriverIsolationHost> host);
void resetNativeDriverIsolationHost();

std::unique_ptr<Database> openNativeDriverWithIsolationSeam(
    const ConnectionProfile &profile,
    const std::function<std::unique_ptr<Database>()> &inProcessFactory);

} // namespace quesail
