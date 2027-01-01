// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/datagen_hooks.hpp"

#include "quesail/document_data_generation.hpp"
#include "quesail/i18n.hpp"
#include "quesail/search_index.hpp"
#include "quesail/table_actions.hpp"

#include <atomic>
#include <stdexcept>

namespace quesail {
namespace {

std::atomic<TableGenerateDataHook> gTableGenerateDataHook{nullptr};
std::atomic<FastLoadSessionGuardFactory> gFastLoadSessionGuardFactory{nullptr};

} // namespace

void registerTableGenerateDataHook(TableGenerateDataHook hook) {
    gTableGenerateDataHook.store(hook, std::memory_order_release);
}

TableGenerateDataHook tableGenerateDataHook() {
    return gTableGenerateDataHook.load(std::memory_order_acquire);
}

void registerFastLoadSessionGuardFactory(FastLoadSessionGuardFactory factory) {
    gFastLoadSessionGuardFactory.store(factory, std::memory_order_release);
}

FastLoadSessionGuardFactory fastLoadSessionGuardFactory() {
    return gFastLoadSessionGuardFactory.load(std::memory_order_acquire);
}

std::shared_ptr<void> makeFastLoadSessionGuard(
    Database &db,
    DatabaseKind driver,
    bool enabled,
    const Cancellation &cancel,
    bool inTransaction) {
    const FastLoadSessionGuardFactory factory = fastLoadSessionGuardFactory();
    if (!factory || !enabled)
        return {};
    return factory(db, driver, enabled, cancel, inTransaction);
}

void invokeTableGenerateData(
    Database &db,
    const ConnectionProfile &profile,
    const TableTask &task,
    const Cancellation &cancel,
    TableTaskResult &out,
    const GenerationProgress &progress,
    const std::function<QString(const QVariant &, DatabaseKind)> &literal,
    const std::function<void()> &beginWrite,
    const std::function<void()> &commitAndReopenTx,
    bool inTransaction) {
    const TableGenerateDataHook hook = tableGenerateDataHook();
    if (!hook) {
        throw std::runtime_error(
            trText(QStringLiteral("数据生成模块未初始化。")).toStdString());
    }
    hook(db, profile, task, cancel, out, progress, literal,
         beginWrite, commitAndReopenTx, inTransaction);
}

DataGenerationTargetKind dataGenerationTargetKind(DatabaseKind kind) {
    if (supportsSearchIndexManagement(kind))
        return DataGenerationTargetKind::Elasticsearch;
    if (isMongoFamily(kind))
        return DataGenerationTargetKind::MongoDb;
    return DataGenerationTargetKind::Relational;
}

bool supportsUnifiedDataGeneration(DatabaseKind kind) {
    return supportsSearchIndexManagement(kind) || isMongoFamily(kind) ||
           supportsTableAction(kind, TableAction::GenerateData);
}

} // namespace quesail
