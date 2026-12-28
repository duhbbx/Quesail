// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QString>

class QCheckBox;
class QLabel;
class QToolButton;

namespace quesail {

enum class QuerySessionControlMode { Transactions, CqlConsistency, None };
enum class QueryDiagnosticMode { None, SqlExplain, CqlTrace, MongoExplain };
enum class QueryResultSurfaceMode { Table, DocumentJson, TimeSeriesChart, Graph };
enum class QueryTemplateFamily { None, Search, Vector, Document, Graph, TimeSeries, Cql };
enum class QueryWorkbenchKind { None, Search, Mongo, Mq, Graph, OlapTs, Kv };

struct QuerySurfaceSpec {
    QString languageName;
    QString editorPlaceholder;
    QString openScriptActionKey;
    QString saveScriptActionKey;
    QString formatActionKey;
    QString optimizeActionKey;
    bool formatSupported = false;
    bool jsonFormatSupported = false;

    QString primaryScopePlaceholder;
    QString secondaryScopePlaceholder;
    QString secondaryScopeSearchPlaceholder;
    QString secondaryScopeTooltip;
    bool hidePrimaryScopeWhenUnselectable = false;

    QuerySessionControlMode sessionControl = QuerySessionControlMode::None;
    bool showTransactionBar = false;
    bool showAcidTransactionControls = false;
    QString nonTransactionalStatusKey;

    bool supportsRunStatement = true;
    bool supportsAst = false;
    bool supportsConversion = false;
    bool supportsOptimize = false;
    bool supportsOutline = false;
    bool supportsSqlResultTabs = false;
    bool supportsPlanTab = false;

    QueryDiagnosticMode diagnostic = QueryDiagnosticMode::None;
    QString diagnosticActionKey;
    QString diagnosticTooltipKey;
    QString planTabTitleKey;

    QueryResultSurfaceMode resultSurface = QueryResultSurfaceMode::Table;
    bool supportsJsonResultView = false;
    QString defaultJsonResultViewMode;
    bool prefersChartTab = false;

    QueryTemplateFamily templateFamily = QueryTemplateFamily::None;
    QueryWorkbenchKind workbenchKind = QueryWorkbenchKind::None;
    QString workbenchActionKey;
    QString workbenchObjectName;
    bool supportsTimeSeriesBar = false;
    bool supportsPagingCursor = false;
    bool supportsFlatTableProjection = false;
    bool supportsGraphCanvasTab = false;
    bool supportsDialectSelector = false;
    QString explainedResultTabTitleKey;
};

bool isHttpDocumentDatabase(DatabaseKind driver);
bool hasQuerySurfaceCompiler(DatabaseKind driver);

QuerySurfaceSpec querySurfaceSpec(DatabaseKind driver,
                                  bool httpEnabled,
                                  bool transactionsSupported,
                                  bool hasCompiler);

QString querySessionStatusText(DatabaseKind driver,
                               bool httpEnabled,
                               bool transactionsSupported);

void updateQueryTransactionBar(const QuerySurfaceSpec &spec,
                               DatabaseKind driver,
                               bool httpEnabled,
                               bool transactionsSupported,
                               bool busy,
                               TransactionState transactionState,
                               QCheckBox *autoCommit,
                               QToolButton *beginTransaction,
                               QToolButton *commitTransaction,
                               QToolButton *rollbackTransaction,
                               QCheckBox *continueOnError,
                               QLabel *transactionStatus);

} // namespace quesail
