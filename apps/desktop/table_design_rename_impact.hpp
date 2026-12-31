#pragma once

#include "quesail/database_types.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/sql/compiler/refactoring_engine.hpp"
#include "quesail/table_design.hpp"
#include "quesail/table_design_impact.hpp"
#include <QVector>

class QWidget;

namespace quesail {
class SemanticGraph;
}

namespace quesail::desktop {

struct TableDesignCrossObjectInput {
  quesail::ConnectionProfile profile;
  quesail::TableDefinition before;
  quesail::TableDefinition after;
  quesail::MetadataSnapshotPtr metadata;
  QVector<quesail::ColumnChangeImpact> externalDependents;
  QString gitRepoRoot;
  QString lineageCachePath;
  const quesail::SemanticGraph *semanticGraph = nullptr;
};

QVector<quesail::ColumnChangeImpact> collectSemanticColumnImpacts(
    const quesail::SemanticGraph *graph,
    const quesail::ConnectionProfile &profile,
    const quesail::TableDefinition &before,
    const QVector<quesail::ColumnChangeSpec> &changes);

quesail::sql::compiler::RefactoringPlan buildTableDesignCrossObjectPlan(
    const TableDesignCrossObjectInput &input);

bool hasTableDesignCrossObjectImpact(
    const quesail::sql::compiler::RefactoringPlan &plan);

bool previewTableDesignCrossObjectImpact(
    QWidget *parent,
    const TableDesignCrossObjectInput &input,
    bool showEmptyNotice = true);

} // namespace quesail::desktop
