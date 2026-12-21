// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/migration_engine.hpp"
#include "quesail/sql/compiler/catalog.hpp"

#include <QHash>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {
namespace migration_proc {

struct ProceduralConversionContext {
    sql::compiler::MemoryCatalog sourceCatalog;
    // Key: folded table name OR folded "schema.table" -> folded column name -> source SQL type string.
    QHash<QString, QHash<QString, QString>> sourceColumnTypes;
    QHash<QString, QVector<QPair<QString, QString>>> sourceTableColumns;
    QString defaultSourceSchema;
    bool emulateSequencesWithTable = false;
    bool caseSensitiveMatching = false;
    QString targetSchema;
    QHash<QString, QString> exactSequenceTargetNames;
    QHash<QString, QString> foldedSequenceTargetNames;
};

ProceduralConversionContext buildProceduralConversionContext(const QVector<MigrationObjectPlan> &objects,
                                                             const QString &defaultSchema,
                                                             DatabaseKind sourceKind);

ProceduralConversionContext buildProceduralConversionContext(const MigrationTaskPlan &plan,
                                                             DatabaseKind sourceKind);

QString expandAnchoredTypesForTarget(const QString &body,
                                     DatabaseKind sourceKind,
                                     DatabaseKind targetKind,
                                     const ProceduralConversionContext *ctx,
                                     int &expandedCount);

bool validateTargetRoutineDdl(const QString &ddl,
                              DatabaseKind targetKind,
                              QString *firstErrorOut = nullptr);

bool tryConvertProceduralStrictViaCompiler(const QString &sourceDdl,
                                           MigrationObjectKind kind,
                                           DatabaseKind sourceKind,
                                           DatabaseKind targetKind,
                                           const ProceduralConversionContext *ctx,
                                           QString &outSql,
                                           QStringList &notes,
                                           DdlConversionStatus &status);

QString lowerProceduralBodyForTarget(const QString &body,
                                     MigrationObjectKind kind,
                                     DatabaseKind sourceKind,
                                     DatabaseKind targetKind,
                                     const ProceduralConversionContext *ctx,
                                     const QString &activeTriggerEvent,
                                     QStringList &notes,
                                     DdlConversionStatus &status);

QStringList detectTargetKernelHardLimits(const QString &ddl,
                                         MigrationObjectKind kind,
                                         DatabaseKind targetKind);

} // namespace migration_proc
} // namespace quesail
