// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "quesail/source_design.hpp"
#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace quesail {

enum class TriggerScopeKind {
    Table,
    Database,
    Schema,
    Ddl,
    Unknown
};

enum class TriggerSqlSecurity {
    Unspecified,
    Definer,
    Invoker
};

struct FirebirdTriggerTypeInfo {
    TriggerScopeKind scope = TriggerScopeKind::Unknown;
    QString timing;
    QStringList events;
    QString eventLabel;
    bool readOnly = false;
    QString readOnlyReason;
};

struct TriggerCapabilities {
    bool structuredHeader = false;
    bool supportsDatabaseScope = false;
    bool supportsMultiEvents = false;
    bool supportsPosition = false;
    bool supportsActiveToggleInHeader = false;
    bool supportsSqlSecurity = false;
    bool supportsComment = false;
    bool supportsActivationMode = false;
    bool supportsOrientation = false;
    bool supportsInsteadOf = false;
    bool supportsTruncateEvent = false;
    bool defaultBodyMode = false;
};

struct TriggerHeaderSpec {
    TriggerScopeKind scope = TriggerScopeKind::Table;
    QString name;
    QString schema;
    QString tableName;
    QString tableSchema;
    QString timing;
    QStringList events;
    QString orientation;
    int position = 0;
    bool active = true;
    QString activationMode;
    TriggerSqlSecurity sqlSecurity = TriggerSqlSecurity::Unspecified;
    QString comment;
    bool readOnly = false;
    QString readOnlyReason;
    QString body;
    bool bodyEditable = true;
};

TriggerCapabilities triggerCapabilities(DatabaseKind kind, const QString &serverVersion = {});
FirebirdTriggerTypeInfo decodeFirebirdTriggerType(int rawType);

QString triggerScopeKey(TriggerScopeKind scope);
TriggerScopeKind triggerScopeFromKey(const QString &key);
QString triggerSqlSecurityKey(TriggerSqlSecurity security);
TriggerSqlSecurity triggerSqlSecurityFromKey(const QString &key);

QString composeFirebirdTriggerDdl(const TriggerHeaderSpec &spec, bool orAlter);
bool parseFirebirdTriggerDdl(const QString &sql, TriggerHeaderSpec &out, QString *errorOut = nullptr);
QString firebirdTriggerTemplate(const CatalogNode &node, bool databaseTrigger = false);

bool parseTriggerHeader(DatabaseKind kind, const QString &sql, const QJsonObject &creationContext,
                        TriggerHeaderSpec &out);
QString composeTriggerDdl(DatabaseKind kind, const TriggerHeaderSpec &spec, bool existing,
                          const QString &fallbackFullSql = {});

QString triggerCommentSql(DatabaseKind kind, const CatalogNode &node, const QString &tableSchema,
                          const QString &tableName, const QString &comment,
                          bool hadExistingComment = false);

} // namespace quesail
