// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "application_settings.hpp"

class QJsonObject;
namespace quesail::ui { class NumberInput; class PreferenceForm; }

QString normalizeSavedSqlOpenTarget(const QString &value);
QString normalizeAiGeneratedSqlTarget(const QString &value);
QString normalizeUnsavedSqlOnExit(const QString &value);
QString normalizeCompletionAutoTableAlias(const QString &value);
QString normalizeCompletionTableAliasStyle(const QString &value);
SqlParamSyntaxPolicy effectiveSqlParamPolicy(const SqlParamSubstitutionSettings &settings,
                                             quesail::DatabaseKind kind);

void readEditorBehaviorSettings(ApplicationSettings &settings, const QJsonObject &root);
void writeEditorBehaviorSettings(const ApplicationSettings &settings, QJsonObject &data);
void exportEditorBehaviorSettings(const ApplicationSettings &settings, QJsonObject &obj);
void importEditorBehaviorSettings(const QJsonObject &obj, ApplicationSettings &target);
quesail::ui::NumberInput *addIdleSessionTimeoutRow(quesail::ui::PreferenceForm *form, const ApplicationSettings &settings);
