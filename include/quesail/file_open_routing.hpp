// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include "quesail/local_file_analytics.hpp"
#include <QString>
#include <QStringList>

class QUrl;

namespace quesail {

enum class OpenFileAction {
    Unsupported,
    SqlScript,
    ErModel,
    FileDatabase,
    TabularSqlFile,
};

struct OpenFileRoute {
    OpenFileAction action = OpenFileAction::Unsupported;
    QString normalizedPath;
    DatabaseKind databaseKind = DatabaseKind::Unknown;
    LocalFileFormat tabularFormat = LocalFileFormat::Auto;
};

bool isQuesailErModelFile(const QString &filePath);
DatabaseKind detectFileDatabaseKindForOpen(const QString &filePath);
OpenFileRoute classifyOpenFilePath(const QString &filePath);
QString resolveDroppedLocalFileUrl(const QUrl &url);
QString suggestFileDatabaseConnectionName(const QString &filePath,
                                          const QStringList &existingNames);

} // namespace quesail
