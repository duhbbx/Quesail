// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "cancellation.hpp"
#include "database.hpp"
#include "database_types.hpp"
#include "source_design.hpp"
#include "types.hpp"

#include <QByteArray>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>
#include <optional>

namespace quesail {

bool supportsRoutineTestWindow(DatabaseKind driver);

enum class RoutineParamDirection {
    In,
    Out,
    InOut,
    Return
};

struct RoutineParamSpec {
    QString name;
    RoutineParamDirection direction = RoutineParamDirection::In;
    QString dataType;
    bool isRefCursor = false;
    QString defaultValue;
    QString value;
    bool isNull = false;
};

struct RoutineProfileLineStat {
    int lineNumber = 0;
    qint64 executions = 0;
    qint64 totalTimeUs = 0;
    qint64 minTimeUs = 0;
    qint64 maxTimeUs = 0;
    double percentOfTotal = 0.0;
    bool isHotspot = false;
    QString sourcePreview;
};

struct RoutineProfileReport {
    QString unitName;
    DatabaseKind driver = DatabaseKind::Unknown;
    qint64 totalTimeUs = 0;
    qint64 totalLinesExecuted = 0;
    qint64 hotspotLineCount = 0;
    bool available = false;
    QString guidance;
    QString rawProfilerSql;
    QVector<RoutineProfileLineStat> lines;
};

struct RoutineTestRunRequest {
    SourceDefinition definition;
    QString testBlockSql;
    QVector<RoutineParamSpec> params;
    bool enableDbmsOutput = true;
    bool enableProfiler = false;
    QString runComment;
    QueryLimits limits;
};

struct RoutineTestRunResult {
    bool succeeded = false;
    bool cancelled = false;
    qint64 elapsedMs = 0;
    QVector<RoutineParamSpec> outParams;
    QVector<QPair<QString, QueryResult>> refCursorTables;
    QStringList dbmsOutputLines;
    std::optional<RoutineProfileReport> profile;
    QString error;
    QString executedSql;
};

QString routineParamDirectionName(RoutineParamDirection direction);

QVector<RoutineParamSpec> extractRoutineParameters(const SourceDefinition &def,
                                                   DatabaseKind driver);

QString generateRoutineTestBlock(const SourceDefinition &def,
                                 DatabaseKind driver,
                                 const QVector<RoutineParamSpec> &params,
                                 bool enableDbmsOutput = true);

QByteArray serializeRoutineTestPreset(const QString &routineName,
                                      const QString &schema,
                                      DatabaseKind driver,
                                      const QVector<RoutineParamSpec> &params,
                                      const QString &customSql = {},
                                      bool enableDbmsOutput = true);

bool parseRoutineTestPreset(const QByteArray &json,
                            QVector<RoutineParamSpec> *paramsOut,
                            QString *customSqlOut = nullptr,
                            bool *enableDbmsOutputOut = nullptr,
                            QString *errorOut = nullptr);

QString checkOracleProfilerAvailabilitySql();

QString buildOracleDamengProfilerScript(const QString &testBlockSql,
                                        const QString &runComment,
                                        DatabaseKind driver);

QString buildOracleDamengProfilerQuerySql(const QString &runComment,
                                          const QString &unitName);

RoutineProfileReport parseOracleDamengProfilerResult(const QueryResult &res,
                                                     const QString &sourceText,
                                                     const QString &unitName,
                                                     DatabaseKind driver);

QString buildPostgresFuncStatQuerySql(const QString &schema,
                                      const QString &funcName);

RoutineProfileReport parsePostgresProfilerDelta(const QueryResult &before,
                                                const QueryResult &after,
                                                const QString &sourceText,
                                                const QString &unitName,
                                                DatabaseKind driver);

QString exportRoutineProfileMarkdown(const RoutineProfileReport &report);
QString exportRoutineProfileCsv(const RoutineProfileReport &report);

RoutineTestRunResult executeRoutineTestRun(Database &db,
                                           const ConnectionProfile &profile,
                                           const RoutineTestRunRequest &req,
                                           const Cancellation &cancel);

} // namespace quesail
