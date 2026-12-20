// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "types.hpp"

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

enum class ThirdPartyClientKind { Auto, Navicat, DBeaver, DataGrip, TablePlus, AnotherRedisDesktop };
enum class ImportConflictPolicy { Skip, Rename, Overwrite };

struct ThirdPartyImportItem {
    ConnectionProfile profile;
    QString groupName;
    QString sourceFormat;
    QString duplicateOfId;
    QString warning;
    bool selected = true;
};

struct ThirdPartyImportPlan {
    ThirdPartyClientKind detectedFormat = ThirdPartyClientKind::Auto;
    QVector<ThirdPartyImportItem> items;
    QStringList warnings;
};

QString thirdPartyClientName(ThirdPartyClientKind kind);

ThirdPartyImportPlan parseThirdPartyConnections(const QByteArray &bytes,
                                                const QString &fileNameHint,
                                                const WorkspaceProfiles &existing,
                                                ThirdPartyClientKind forced = ThirdPartyClientKind::Auto);

WorkspaceProfiles applyThirdPartyImport(WorkspaceProfiles current,
                                          const ThirdPartyImportPlan &plan,
                                          ImportConflictPolicy policy);

QVector<ThirdPartyImportItem> parseSqlarkConnectionsJson(const QByteArray &jsonBytes,
                                                         QStringList *warnings = nullptr);
void normalizeImportedConnectionForSecretStorage(ConnectionProfile &profile,
                                                 bool wantsSavedPassword = false);
QVector<ThirdPartyImportItem> parseIdeaNonStandardDataSourcesXml(const QByteArray& xmlBytes,
                                                                 QStringList* warnings = nullptr);
DatabaseKind resolveDbeaverImportedDatabaseKind(const QString& driverId, const QString& jdbcUrl);
QString remapImportedCrossPlatformPath(const QString& rawPath,
                                       const QString& targetHomeDir,
                                       bool targetIsUnix = true);
QByteArray normalizeNavicatConnectionFileContent(const QByteArray& rawBytes);

} // namespace quesail
