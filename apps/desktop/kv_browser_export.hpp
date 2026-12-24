// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "kv_browser_pane.hpp"

#include <QString>
#include <QVector>

namespace quesail {

enum class KvExportFormat {
    Json,
    Yaml,
    Properties,
};

QString kvExportFormatExtension(KvExportFormat format);
QString kvEntryExportKey(DatabaseKind kind, const KvTreeEntry &entry);
QString serializeKvEntries(const QVector<KvTreeEntry> &entries,
                           KvExportFormat format,
                           DatabaseKind kind);

struct KvDiffLine {
    enum class Kind { Equal, Added, Removed };
    Kind kind = Kind::Equal;
    int leftLine = 0;
    int rightLine = 0;
    QString text;
};

QVector<KvDiffLine> computeKvLineDiff(const QString &leftText,
                                      const QString &rightText,
                                      int maxLines = 2000);

QString formatKvUnifiedDiff(const QString &leftTitle,
                            const QString &leftText,
                            const QString &rightTitle,
                            const QString &rightText);

} // namespace quesail
