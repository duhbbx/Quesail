// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database_types.hpp"
#include <QPair>
#include <QString>
#include <QVector>

namespace quesail {

struct SqlLiveTemplate {
    QString trigger;
    QString description;
    QString body;
    bool builtIn = true;
};

struct TemplateTabStopSpan {
    int offset = 0;
    int length = 0;
};

struct TemplateTabStopGroup {
    int index = 0;
    QVector<TemplateTabStopSpan> spans;
};

struct TemplateExpansionResult {
    bool matched = false;
    int replaceStart = 0;
    int replaceEnd = 0;
    QString expandedText;
    QVector<TemplateTabStopGroup> groups;
    int endCursorOffset = 0;
    QString triggerLabel;
};

QVector<SqlLiveTemplate> builtInSqlLiveTemplates();
QVector<SqlLiveTemplate> loadCustomSqlLiveTemplates();
void saveCustomSqlLiveTemplates(const QVector<SqlLiveTemplate> &items);
QVector<SqlLiveTemplate> mergedSqlLiveTemplates();
QVector<QPair<QString, QString>> builtInSqlPostfixRules();

TemplateExpansionResult parseLiveTemplateBody(const QString &body,
                                              int replaceStart = 0,
                                              int replaceEnd = 0,
                                              const QString &triggerLabel = {});

TemplateExpansionResult tryExpandSqlPostfix(const QString &sql,
                                            int cursorOffset,
                                            DatabaseKind dialect);

TemplateExpansionResult tryExpandSqlLiveTemplate(const QString &sql,
                                                 int cursorOffset,
                                                 const QVector<SqlLiveTemplate> &templates);

} // namespace quesail
