// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include <QJsonArray>
#include <QStringList>
#include <QVector>

namespace quesail {
struct AiSkill {
    QString id, name, description, directory, file;
};

QVector<AiSkill> discoverAiSkills(const QStringList &roots);
QString readAiSkill(const AiSkill &skill);
QString readAiSkillFile(const AiSkill &skill, const QString &relative);
QStringList defaultAiSkillRoots(const QString &additional = {});
QJsonArray aiSkillCatalog(const QVector<AiSkill> &skills);
}
