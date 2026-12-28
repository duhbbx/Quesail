// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/data_transfer.hpp"

#include <QString>
#include <QStringList>
#include <QVector>
#include <optional>

namespace quesail {

enum class DdlConversionStatus {
    AutoSuccess,    // 等价转换
    Warning,        // 兼容转换
    Degradable,     // 可降级
    Skippable,      // 可跳过
    ManualRequired, // 必须人工处理
    ManuallyEdited  // 已人工编辑
};

enum class PartitionMigrationPolicy {
    PreserveEquivalent,
    DowngradeToPlainTable,
    ManualReview
};

// ---------------------------------------------------------------------------
// Unified M + N Migration Intermediate Representations (IR)
// Every source dialect (M) lowers into a canonical IR; every target dialect (N)
// renders from that canonical IR without point-to-point (M x N) rules.
// ---------------------------------------------------------------------------

enum class DefaultExprKind {
    Empty,
    CurrentTimestamp,
    CurrentUtcTimestamp,
    CurrentDate,
    CurrentTime,
    Uuid,
    SequenceNextVal,
    Literal,
    RawExpression
};

struct DefaultExprIR {
    DefaultExprKind kind = DefaultExprKind::Empty;
    QString value;
    QString sequenceSchema;
    QString sequenceName;
    QString rawSource;
};

struct SequenceSpecIR {
    bool parsed = false;
    DatabaseKind sourceKind = DatabaseKind::Unknown;
    QString schema;
    QString name;
    QString dataType;
    std::optional<QString> startWith;
    std::optional<QString> incrementBy;
    std::optional<QString> minValue;
    std::optional<QString> maxValue;
    std::optional<QString> cacheSize;
    bool noMinValue = false;
    bool noMaxValue = false;
    bool noCache = false;
    bool cycle = false;
    std::optional<bool> ordered;
};

enum class CustomTypeKind { Unknown, Enum, Composite, TableType, ScalarAlias, Range };

struct CustomTypeFieldIR {
    QString name;
    QString sourceType;
    bool nullable = true;
};

struct CustomTypeSpecIR {
    bool parsed = false;
    CustomTypeKind kind = CustomTypeKind::Unknown;
    DatabaseKind sourceKind = DatabaseKind::Unknown;
    QString schema;
    QString name;
    QString baseType;
    bool nullable = true;
    QStringList enumValues;
    QVector<CustomTypeFieldIR> fields;
    QString rawSource;
};

struct ViewSpecIR {
    QString schema;
    QString name;
    QString query;
    bool schemaBound = false;
};

enum class IndexKeyOrder { Unspecified, Ascending, Descending };

struct IndexKeyIR {
    QString column;
    IndexKeyOrder order = IndexKeyOrder::Unspecified;
    int prefixLength = 0;
};

enum class IndexStorageType { BTree, Hash, Bitmap, ColumnStore, Spatial, FullText, Unknown };

enum class ConversionDisposition { Equivalent, Compatible, Degradable, Skippable, ManualRequired };

// Coverage concerns modeled features only. Execution and independent observations
// must never upgrade the coverage of the source definition.
enum class SemanticCoverage { Unassessed, Modeled, Partial, Unparsed };
enum class SemanticFeature {
    ColumnStore, Clustering, AccessMethod, IncludedColumns, FilterPredicate,
    ExpressionKeys, Uniqueness, DisabledState, SchemaBinding, ViewQuery, Unknown
};
enum class SemanticCheck { NotChecked, Skipped, Matched, Mismatch, Inconclusive };

struct SemanticAudit {
    SemanticCoverage coverage = SemanticCoverage::Unassessed;
    QVector<SemanticFeature> atRisk;
    SemanticCheck check = SemanticCheck::NotChecked;
    QString detail;
};

QString semanticAuditSummary(const SemanticAudit &audit);
SemanticAudit assessViewSemantics(const QString &sourceDdl, DatabaseKind source, DatabaseKind target);
void compareViewColumns(SemanticAudit &, const QStringList &source, const QStringList &target, Qt::CaseSensitivity);

struct IndexIR {
    QString name;
    QString rawMethod;
    IndexStorageType storageKind = IndexStorageType::BTree;
    bool unique = false;
    bool clustered = false;
    bool constraint = false;
    bool enabled = true;
    bool hasExpressionKeys = false;
    QVector<IndexKeyIR> keyColumns;
    QStringList includeColumns;
    QStringList columnStoreColumns;
    QString predicate;
};

struct IndexMigrationDecision {
    IndexIR ir;
    SemanticAudit audit;
    ConversionDisposition disposition = ConversionDisposition::Equivalent;
    DdlConversionStatus conversionStatus = DdlConversionStatus::AutoSuccess;
    QString storageLabel;
    QString categoryLabel;
    QString reason;
    QString impact;
    QString recommendation;
    bool allowAiSuggestion = true;
    bool canDegradeToBTree = false;
};

IndexStorageType classifyIndexStorageType(const QString &rawMethod, bool *clusteredOut = nullptr);
QString indexStorageTypeLabel(IndexStorageType kind, bool clustered = false);
QString conversionDispositionLabel(ConversionDisposition disposition);
DdlConversionStatus conversionStatusFromDisposition(ConversionDisposition disposition);
void compareIndexSemantics(SemanticAudit &, const IndexIR &expected, const IndexIR &observed, Qt::CaseSensitivity);
IndexIR parseIndexToIr(const TableObject &index, DatabaseKind sourceKind);
IndexMigrationDecision evaluateIndexMigration(const TableObject &index,
                                              DatabaseKind sourceKind,
                                              DatabaseKind targetKind,
                                              const QVector<TableColumn> &targetColumns);

std::optional<QVector<IndexKeyIR>> parseIndexKeysToIr(const TableObject &, DatabaseKind);
QString renderIndexKeysFromIr(const QVector<IndexKeyIR> &, DatabaseKind);
QString unsupportedIndexMigration(const TableObject &, const std::optional<QVector<IndexKeyIR>> &,
                                  const QVector<TableColumn> &);

ViewSpecIR parseViewDdlToIr(const QString &ddl, DatabaseKind sourceKind);
QString renderViewFromIr(const ViewSpecIR &view, const QString &targetQuery, DatabaseKind targetKind);

struct RoutineBodyIR {
    struct TemporalCall {
        qsizetype offset;
        qsizetype length;
        DefaultExprIR expression;
    };

    QString sql;
    QVector<TemporalCall> temporalCalls;
    bool usesTransitionRows = false;
    bool usesJsonRowSerialization = false;
    bool usesExceptionHandling = false;
    bool usesTransactionControl = false;
    bool readsGeneratedIdentity = false;
};

struct TriggerHeaderIR {
    bool parsed = false;
    DatabaseKind sourceKind = DatabaseKind::Unknown;
    QString schema;
    QString name;
    QString tableSchema;
    QString tableName;
    QString timing;    // "BEFORE" / "AFTER" / "INSTEAD OF"
    QStringList events; // e.g. {"INSERT", "UPDATE", "DELETE"}
    QStringList updateOfColumns; // e.g. {"salary"} from UPDATE OF salary
    QString whenCondition;       // e.g. "NEW.salary <> OLD.salary" from WHEN (...)
    RoutineBodyIR body;
    bool rowLevel = true;
    bool usesRowSetPseudoTables = false; // e.g. SQL Server INSERTED/DELETED
    bool usesOracleNewOld = false;       // e.g. Oracle/Dameng :NEW/:OLD
};

struct RoutineParamIR {
    QString name;
    QString mode; // "IN", "OUT", "IN OUT"
    QString sourceType;
    QString defaultValue;
    bool readOnly = false;
};

struct RoutineHeaderIR {
    bool parsed = false;
    bool isFunction = false;
    DatabaseKind sourceKind = DatabaseKind::Unknown;
    QString schema;
    QString name;
    QVector<RoutineParamIR> params;
    QString returnType;
    RoutineBodyIR body;
    bool hasComplexControlFlow = false;
};

// Default Expression IR (M -> IR -> N)
DefaultExprIR parseDefaultExprToIr(const QString &expr, DatabaseKind sourceKind);
QString renderDefaultExprFromIr(const DefaultExprIR &ir, DatabaseKind targetKind,
                                const QString &colName = {}, QStringList *warnings = nullptr);

// Sequence IR (M -> IR -> N)
SequenceSpecIR parseSequenceDdlToIr(const QString &ddl, DatabaseKind sourceKind);
QString renderSequenceIr(const SequenceSpecIR &spec, DatabaseKind targetKind,
                         QStringList &notes, DdlConversionStatus &status);

// Custom Type IR (M -> IR -> N)
CustomTypeSpecIR parseCustomTypeDdlToIr(const QString &ddl, DatabaseKind sourceKind);
QString renderCustomTypeIr(const CustomTypeSpecIR &spec, DatabaseKind targetKind,
                           QStringList &notes, DdlConversionStatus &status);

// Trigger & Routine Header IR (M -> IR -> N structural fallback when full compiler IR cannot lower)
TriggerHeaderIR parseTriggerHeaderToIr(const QString &ddl, DatabaseKind sourceKind);
QString renderTriggerFromIr(const TriggerHeaderIR &ir, DatabaseKind targetKind,
                            QStringList &notes, DdlConversionStatus &status);
QString renderRoutineBody(const RoutineBodyIR &body, DatabaseKind targetKind);

RoutineHeaderIR parseRoutineHeaderToIr(const QString &ddl, DatabaseKind sourceKind, bool isFunction);
QString renderRoutineFromIr(const RoutineHeaderIR &ir, DatabaseKind targetKind,
                            QStringList &notes, DdlConversionStatus &status);

QString lowerPortableQueryFunctionsForCompilerIr(const QString &querySql,
                                                 DatabaseKind sourceKind,
                                                 DatabaseKind targetKind,
                                                 QStringList &notes,
                                                 DdlConversionStatus &status);

} // namespace quesail
