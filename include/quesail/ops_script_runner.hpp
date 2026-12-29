// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "cancellation.hpp"
#include "database.hpp"
#include "database_types.hpp"
#include "types.hpp"

#include <QChar>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>
#include <optional>

namespace quesail {

enum class OpsScriptDialect {
    Auto,
    OracleSqlPlus,
    PostgresPsql,
    MySqlCli
};

enum class OpsScriptStepKind {
    Sql,
    PlSqlBlock,
    Exec,
    Prompt,
    SpoolStart,
    SpoolOff,
    Define,
    Undefine,
    SetDefine,
    Variable,
    Include,
    Copy,
    MetaCommand,
    DelimiterChange,
    UseDatabase,
    Timing,
    Comment,
    Notice
};

struct OpsCopyDirective {
    bool isFrom = false;
    QString tableName;
    QStringList columns;
    QString filePath;
    QString format; // "csv", "tsv", "text"
    QChar delimiter = QLatin1Char(',');
    bool header = false;
    QString nullString;
    QChar quoteChar = QLatin1Char('"');
    QString encoding;
    qint64 maxRows = 100000;
    qint64 maxBytes = 64LL * 1024LL * 1024LL;
};

struct OpsScriptStep {
    int index = 0;
    OpsScriptStepKind kind = OpsScriptStepKind::Sql;
    QString sourceFile;
    int lineNumber = 0;
    int includeDepth = 0;
    QString rawText;
    QString sql;
    QString message;
    QString key;
    QString value;
    bool append = false;
    bool enabled = true;
    bool executable = false;
    std::optional<OpsCopyDirective> copy;
};

struct OpsScriptOptions {
    OpsScriptDialect dialect = OpsScriptDialect::Auto;
    DatabaseKind driver = DatabaseKind::Unknown;
    QString baseDir;
    QString rootFilePath;
    int maxIncludeDepth = 16;
    QChar defineChar = QLatin1Char('&');
    bool defineEnabled = true;
    QMap<QString, QString> variables;
    qint64 maxCopyRows = 100000;
    qint64 maxCopyBytes = 64LL * 1024LL * 1024LL;
};

struct OpsScriptPlan {
    OpsScriptDialect dialect = OpsScriptDialect::Auto;
    QVector<OpsScriptStep> steps;
    QStringList includeTree;
    QStringList includedFiles;
    QStringList variablesFound;
    QMap<QString, QString> resolvedVariables;
    QStringList warnings;
    QStringList errors;
    bool ok = true;
};

struct OpsScriptRunOptions {
    QMap<QString, QString> variables;
    bool continueOnError = false;
    bool timingEnabled = false;
    int maxRowsPerStatement = 1000;
    qint64 maxBytesPerStatement = 16LL * 1024LL * 1024LL;
    qint64 maxCopyRows = 100000;
    qint64 maxCopyBytes = 64LL * 1024LL * 1024LL;
    QString spoolOverridePath;
    QString baseDir;
    QChar defineChar = QLatin1Char('&');
    bool defineEnabled = true;
    QueryLimits limits;
};

struct OpsScriptStepResult {
    int stepIndex = 0;
    OpsScriptStepKind kind = OpsScriptStepKind::Sql;
    bool succeeded = true;
    bool skipped = false;
    bool cancelled = false;
    qint64 elapsedMs = 0;
    qint64 affectedRows = 0;
    qint64 rowsReturned = 0;
    QString outputText;
    QString error;
    QString spoolFile;
    QString sql;
};

struct OpsScriptRunResult {
    bool succeeded = true;
    bool cancelled = false;
    int totalSteps = 0;
    int executedSteps = 0;
    int succeededSteps = 0;
    int failedSteps = 0;
    qint64 totalElapsedMs = 0;
    QStringList promptLog;
    QStringList spoolFiles;
    QStringList variableNotices;
    QStringList warnings;
    QString error;
    QVector<OpsScriptStepResult> stepResults;
};

QString opsScriptDialectName(OpsScriptDialect dialect);
QString opsScriptStepKindName(OpsScriptStepKind kind);

OpsScriptDialect detectOpsScriptDialect(const QString &scriptText, DatabaseKind driver);

QStringList extractSubstitutionVariables(const QString &scriptText,
                                         OpsScriptDialect dialect,
                                         QChar defineChar = QLatin1Char('&'));

OpsScriptPlan planOpsScript(const QString &scriptText, const OpsScriptOptions &options);

OpsScriptRunResult executeOpsScript(
    Database &db,
    const OpsScriptPlan &plan,
    const OpsScriptRunOptions &runOpts,
    const Cancellation &cancel,
    const std::function<void(int done, int total, const OpsScriptStepResult &)> &onStep = {});

} // namespace quesail
