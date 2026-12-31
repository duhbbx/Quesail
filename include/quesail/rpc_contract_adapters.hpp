// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/change_plan.hpp"
#include "quesail/database_storage_usage.hpp"
#include "quesail/rpc_contracts_generated.hpp"
#include "quesail/sql_policy_guard.hpp"

#include <QJsonObject>

namespace quesail::rpc {

StorageUsageItemDto toRpcDto(const StorageUsageItem &item);
StorageUsageItem fromRpcDto(const StorageUsageItemDto &dto);

DatabaseStorageSnapshotResponse toRpcDto(const DatabaseStorageSnapshot &snapshot);
DatabaseStorageSnapshot fromRpcDto(const DatabaseStorageSnapshotResponse &dto);

VerifyChangePlanResponse toRpcDto(const ChangePlan &plan);
ChangePlanRequest toDomainChangePlanRequest(const VerifyChangePlanRequest &req,
                                            const SemanticGraph *graph = nullptr);

VerifyChangePlanResponse executeVerifyChangePlanRpc(const VerifyChangePlanRequest &req,
                                                    const SemanticGraph *graph = nullptr);
QJsonObject dispatchVerifyChangePlanJsonRpc(const QJsonObject &params,
                                            const SemanticGraph *graph = nullptr);

RollbackPlanResponse toRpcDto(const PreChangeRollbackPlan &plan);
PolicyCheckResponse toRpcDto(const SqlPolicyEvaluation &eval);

QJsonObject dispatchRollbackPlanJsonRpc(const QJsonObject &params,
                                        DatabaseKind (*parseDriver)(const QString &) = nullptr,
                                        QString *errorOut = nullptr);
QJsonObject dispatchPolicyCheckJsonRpc(const QJsonObject &params,
                                       DatabaseKind (*parseDriver)(const QString &) = nullptr,
                                       QString *errorOut = nullptr);

} // namespace quesail::rpc
