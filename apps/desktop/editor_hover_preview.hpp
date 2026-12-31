// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/metadata_cache.hpp"
#include <cstddef>
#include <optional>
#include <string>

struct EditorCompletionResult;

namespace quesail {
class SemanticGraph;
struct EntityId;
}

namespace quesail::sql::compiler {
struct SymbolInfo;
}

namespace quesail::ui {

bool isNavigableSourceObjectKind(const QString &kind);
std::optional<quesail::MetadataObject> findCachedRoutineOrSourceObject(
    const quesail::MetadataSnapshotPtr &primary,
    const QVector<quesail::MetadataSnapshotPtr> &related,
    const QString &diagnosticSchema,
    const QString &identSchema,
    const QString &identObject,
    bool exactCase);
DiagnosticCard::ObjectPreview buildMetadataObjectHoverPreview(const quesail::MetadataObject &obj);
DiagnosticCard::ObjectPreview buildLocalSymbolObjectHoverPreview(const quesail::sql::compiler::SymbolInfo &info);
DiagnosticCard::ObjectPreview buildColumnHoverPreview(const quesail::sql::compiler::SymbolInfo &info,
                                                      const quesail::MetadataSnapshotPtr &primary,
                                                      const QVector<quesail::MetadataSnapshotPtr> &related = {},
                                                      int line = 0,
                                                      int column = 0);
QString formatLocalSymbolHoverHeading(const quesail::sql::compiler::SymbolInfo &info);
std::optional<quesail::CachedObjectName> buildLocateTargetForMetadataObject(const quesail::MetadataObject &obj,
                                                                            const QString &defaultDatabase = {},
                                                                            const QString &defaultSchema = {});
std::optional<quesail::CachedObjectName> buildLocateTargetForSymbol(const quesail::sql::compiler::SymbolInfo &info,
                                                                    const quesail::MetadataSnapshotPtr &primary = {},
                                                                    const QVector<quesail::MetadataSnapshotPtr> &related = {},
                                                                    const QString &defaultDatabase = {},
                                                                    const QString &defaultSchema = {});
bool enrichHoverPreviewFromLspSession(DiagnosticCard::ObjectPreview &preview,
                                      const std::string &uri,
                                      std::size_t byteOffset);
void enrichHoverPreviewFromSemanticGraph(DiagnosticCard::ObjectPreview &preview,
                                         const quesail::SemanticGraph *graph,
                                         const quesail::EntityId &entityId);
void enrichMetadataObjectHoverFromSemanticGraph(DiagnosticCard::ObjectPreview &preview,
                                                const quesail::SemanticGraph *graph,
                                                const quesail::MetadataObject &obj,
                                                const quesail::MetadataSnapshotPtr &primary,
                                                const QString &defaultDatabase = {},
                                                const QString &defaultSchema = {});
void enrichColumnHoverFromSemanticGraph(DiagnosticCard::ObjectPreview &preview,
                                        const quesail::SemanticGraph *graph,
                                        const quesail::sql::compiler::SymbolInfo &info,
                                        const quesail::MetadataSnapshotPtr &primary,
                                        const QString &defaultDatabase = {},
                                        const QString &defaultSchema = {});
void enrichCompletionResultFromSemanticGraph(EditorCompletionResult &result,
                                             const quesail::SemanticGraph *graph,
                                             const quesail::MetadataSnapshotPtr &primary,
                                             const QString &defaultDatabase = {},
                                             const QString &defaultSchema = {});

} // namespace quesail::ui
