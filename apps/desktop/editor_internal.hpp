#pragma once
#include "editor.hpp"
#include "quesail/sql/compiler/symbol_info.hpp"
#include <QPair>
#include <QString>
#include <QVector>

struct LocalSymbolHighlightResult {
  quesail::sql::compiler::SqlSymbolKind kind = quesail::sql::compiler::SqlSymbolKind::None;
  QString name;
  QVector<QPair<int, int>> ranges;
  QVector<bool> isWrite;
  bool linkedEditable = false;
};

LocalSymbolHighlightResult collectLocalSymbolHighlights(
    const QString &source, int caretPos, quesail::DatabaseKind kind,
    quesail::sql::compiler::Dialect fallbackDialect, quesail::sql::compiler::SqlExtension ext,
    const quesail::sql::compiler::ServerVersionOptions &versions,
    const QString &database, const QString &schema,
    const quesail::MetadataSnapshotPtr &metadata);

enum class EditorSnapshotMatch { Exact, CompletionOnlyFallback, Reject };

EditorSnapshotMatch classifyEditorMetadataSnapshot(
    const quesail::MetadataSnapshot &snapshot,
    quesail::DatabaseKind kind,
    const QString &database,
    const QString &schema);
