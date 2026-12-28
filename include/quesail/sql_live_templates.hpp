// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database_types.hpp"
#include <QByteArray>
#include <QPair>
#include <QString>
#include <QVector>

namespace quesail {

enum class TemplateTriggerKey {
    TabOnly = 0,
    SpaceOrTab
};

enum class TemplateScopeKind {
    Global = 0,
    DialectFamily,
    DatabaseKind
};

enum class LiveTemplateKeywordCase {
    Preserve = 0,
    Upper,
    Lower
};

struct SqlLiveTemplate {
    QString trigger;
    QString description;
    QString body;
    bool builtIn = true;
    QString id;
    TemplateScopeKind scopeKind = TemplateScopeKind::Global;
    QString scopeKey;
    TemplateTriggerKey triggerKey = TemplateTriggerKey::TabOnly;
    bool enabled = true;
    bool triggerCompletionAfter = false;
    bool statementStartOnly = false;
};

struct SqlLiveTemplateSettings {
    bool liveTemplatesEnabled = true;
    bool autoReplaceOnSpace = true;
    bool followKeywordCase = true;
    bool showInCompletion = true;
};

struct LiveTemplateContext {
    DatabaseKind dialect = DatabaseKind::PostgreSQL;
    QString database;
    QString schema;
    QString user;
    QString clipboard;
    LiveTemplateKeywordCase keywordCase = LiveTemplateKeywordCase::Preserve;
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
    bool triggerCompletionAfter = false;
    QString templateId;
};

void setLiveTemplatesStoragePath(const QString &filePath);
QString liveTemplatesStoragePath();
SqlLiveTemplateSettings loadLiveTemplateSettings();
void saveLiveTemplateSettings(const SqlLiveTemplateSettings &settings);
void setLiveTemplateKeywordCase(LiveTemplateKeywordCase mode);
LiveTemplateKeywordCase liveTemplateKeywordCase();

QString liveTemplateDialectFamilyKey(DatabaseKind dialect);
QString liveTemplateScopeDisplayName(TemplateScopeKind kind, const QString &scopeKey);
bool templateMatchesDialect(const SqlLiveTemplate &tpl, DatabaseKind dialect);
int templateScopeSpecificity(const SqlLiveTemplate &tpl, DatabaseKind dialect);

QVector<SqlLiveTemplate> builtInSqlLiveTemplates();
QVector<SqlLiveTemplate> builtInSqlLiveTemplatesForDialect(DatabaseKind dialect);
QVector<SqlLiveTemplate> loadCustomSqlLiveTemplates();
void saveCustomSqlLiveTemplates(const QVector<SqlLiveTemplate> &items);
void resetAllCustomSqlLiveTemplates();
QVector<SqlLiveTemplate> mergedSqlLiveTemplates();
QVector<SqlLiveTemplate> activeSqlLiveTemplatesForDialect(DatabaseKind dialect);
QVector<QPair<QString, QString>> builtInSqlPostfixRules();

QString applyTemplateKeywordCase(const QString &body, LiveTemplateKeywordCase mode);

TemplateExpansionResult parseLiveTemplateBody(const QString &body,
                                              int replaceStart = 0,
                                              int replaceEnd = 0,
                                              const QString &triggerLabel = {});
TemplateExpansionResult parseLiveTemplateBody(const QString &body,
                                              int replaceStart,
                                              int replaceEnd,
                                              const QString &triggerLabel,
                                              const LiveTemplateContext &ctx);

TemplateExpansionResult tryExpandSqlPostfix(const QString &sql,
                                            int cursorOffset,
                                            DatabaseKind dialect);

TemplateExpansionResult tryExpandSqlLiveTemplate(const QString &sql,
                                                 int cursorOffset,
                                                 const QVector<SqlLiveTemplate> &templates);
TemplateExpansionResult tryExpandSqlLiveTemplate(const QString &sql,
                                                 int cursorOffset,
                                                 const QVector<SqlLiveTemplate> &templates,
                                                 bool viaSpace,
                                                 const LiveTemplateContext &ctx);

bool isSqlLiveTemplateAtStatementStart(const QString &sql, int wordStart);
bool isSqlLiveTemplateAfterAsKeyword(const QString &sql, int wordStart);
bool isSqlLiveTemplateCursorInCommentOrString(const QString &sql, int cursorOffset);

QVector<SqlLiveTemplate> importLiveTemplatesJson(const QByteArray &json, QString *errorOut = nullptr);
QByteArray exportLiveTemplatesJson(const QVector<SqlLiveTemplate> &items);
QVector<SqlLiveTemplate> importAutoReplaceTxt(const QString &text,
                                              TemplateScopeKind scopeKind = TemplateScopeKind::Global,
                                              const QString &scopeKey = {});
QString exportAutoReplaceTxt(const QVector<SqlLiveTemplate> &items);

} // namespace quesail
