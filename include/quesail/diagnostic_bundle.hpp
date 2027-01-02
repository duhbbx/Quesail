// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QString>
#include <QStringList>
#include <QtGlobal>

namespace quesail {

struct DiagnosticBundleRequest {
    QString dataDirectory;
    QString outputZipPath;
    QString appVersion;
    QString uiSmoothnessReport;
    QString startupReport;
    QString workspaceSummaryJson;
    qint64 maxFileBytes = 512 * 1024;
    qint64 maxMinidumpBytes = 4 * 1024 * 1024;
};

struct DiagnosticBundleResult {
    bool ok = false;
    QString outputPath;
    QString error;
    QStringList includedEntries;
    QString issueMarkdownSummary;
};

QString scrubDiagnosticText(const QString &text);
QString buildIssueMarkdownSummary(const DiagnosticBundleRequest &request);
DiagnosticBundleResult exportDiagnosticBundle(const DiagnosticBundleRequest &request);

} // namespace quesail
