#pragma once

#include <QJsonObject>
#include <QStringList>
#include <optional>

class QWidget;

namespace quesail::searchui {

std::optional<QJsonObject> promptCreateSearchIndex(QWidget *parent, const QString &initialIndex = {});
std::optional<QJsonObject> promptEditSearchSettings(QWidget *parent, const QString &index,
                                                    const QString &uuid, const QJsonObject &currentSettings);
std::optional<QJsonObject> promptEditSearchMapping(QWidget *parent, const QString &index,
                                                   const QString &uuid, const QJsonObject &currentMapping);
std::optional<QJsonObject> promptSearchDocument(QWidget *parent, const QString &index,
                                                const QString &documentId, const QJsonObject &initialDoc,
                                                bool existing);
std::optional<QJsonObject> promptSearchBulkImport(QWidget *parent, const QString &defaultIndex);
std::optional<QJsonObject> promptSearchAlias(QWidget *parent, const QStringList &indices,
                                           const QString &initialIndex = {}, const QString &initialAlias = {});
std::optional<QJsonObject> promptSearchTemplate(QWidget *parent, const QString &initialName = {},
                                              const QJsonObject &initialTemplate = {});
std::optional<QJsonObject> promptSearchReindex(QWidget *parent, const QStringList &indices,
                                             const QString &initialSource = {});
bool confirmSearchTargetName(QWidget *parent, const QString &title,
                             const QString &description, const QString &targetName,
                             const QString &confirmButtonText = QStringLiteral("确认删除"));

} // namespace quesail::searchui
