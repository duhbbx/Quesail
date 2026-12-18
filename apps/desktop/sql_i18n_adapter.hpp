#pragma once

#include <QString>

namespace quesail::desktop {

QString localizeCompletionDetail(const QString &rawDetail);
QString localizeSqlLintMessage(const QString &ruleId, const QString &rawMessage);
QString localizeSqlQuickFixTitle(const QString &fixId, const QString &rawTitle);

} // namespace quesail::desktop
