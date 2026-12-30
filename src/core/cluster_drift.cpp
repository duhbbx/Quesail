// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/cluster_drift.hpp"

#include <QHash>
#include <QSet>

namespace quesail {
namespace {

QString csvCell(const QString &value) {
    QString out = value;
    if (out.contains(QLatin1Char(',')) || out.contains(QLatin1Char('"')) ||
        out.contains(QLatin1Char('\n')) || out.contains(QLatin1Char('\r'))) {
        out.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QLatin1Char('"') + out + QLatin1Char('"');
    }
    return out;
}

QString mdCell(const QString &value) {
    QString out = value;
    out.replace(QLatin1Char('|'), QStringLiteral("\\|"));
    out.replace(QLatin1Char('\n'), QStringLiteral(" "));
    return out;
}

QString rowValueSummary(const QVector<QVariant> &row,
                        int keyColumnIndex,
                        int valueColumnIndex,
                        int colCount) {
    if (valueColumnIndex >= 0 && valueColumnIndex < colCount && valueColumnIndex < int(row.size())) {
        return row.at(valueColumnIndex).isNull() ? QStringLiteral("(NULL)") : row.at(valueColumnIndex).toString();
    }
    QStringList parts;
    for (int c = 0; c < colCount; ++c) {
        if (c == keyColumnIndex && colCount > 1)
            continue;
        if (c < int(row.size()))
            parts.append(row.at(c).isNull() ? QStringLiteral("(NULL)") : row.at(c).toString());
        else
            parts.append(QString{});
    }
    return parts.join(QStringLiteral(" | "));
}

} // namespace

ClusterDriftReport computeClusterBroadcastDrift(const ClusterSqlBroadcastResult &result,
                                                int keyColumnIndex,
                                                int valueColumnIndex) {
    ClusterDriftReport report;
    QVector<const ClusterSqlNodeOutcome *> nodes;
    for (const auto &o : result.outcomes) {
        if (!o.succeeded || (o.targetLabel.isEmpty() && o.endpoint.isEmpty()))
            continue;
        nodes.push_back(&o);
        report.nodeLabels.append(o.targetLabel.isEmpty() ? o.endpoint : o.targetLabel);
    }
    if (nodes.isEmpty())
        return report;

    const auto &firstCols = nodes.first()->columns;
    const bool useRowIndex = (keyColumnIndex < 0 || int(firstCols.size()) <= 1 || keyColumnIndex >= int(firstCols.size()));
    report.keyColumn = useRowIndex ? QStringLiteral("#row") : firstCols.at(keyColumnIndex);

    QStringList keyOrder;
    QSet<QString> seenKeys;
    QVector<QHash<QString, QString>> perNodeMaps;
    perNodeMaps.resize(int(nodes.size()));

    for (int ni = 0; ni < int(nodes.size()); ++ni) {
        const auto *node = nodes.at(ni);
        const int colCount = int(node->columns.size());
        QHash<QString, int> dupCount;
        for (int r = 0; r < int(node->rows.size()); ++r) {
            const auto &row = node->rows.at(r);
            QString key;
            if (useRowIndex || keyColumnIndex >= int(row.size())) {
                key = QStringLiteral("#%1").arg(r + 1);
            } else {
                key = row.at(keyColumnIndex).isNull() ? QStringLiteral("(NULL)") : row.at(keyColumnIndex).toString();
                const int cnt = dupCount.value(key, 0);
                dupCount.insert(key, cnt + 1);
                if (cnt > 0)
                    key = QStringLiteral("%1 [%2]").arg(key).arg(cnt + 1);
            }
            if (!seenKeys.contains(key)) {
                seenKeys.insert(key);
                keyOrder.append(key);
            }
            perNodeMaps[ni].insert(key, rowValueSummary(row, useRowIndex ? -1 : keyColumnIndex, valueColumnIndex, colCount));
        }
    }

    report.rows.reserve(int(keyOrder.size()));
    for (const QString &key : keyOrder) {
        ClusterDriftRow drow;
        drow.key = key;
        bool allPresent = true;
        QString baseline;
        bool hasBaseline = false;
        bool diff = false;
        for (int ni = 0; ni < int(nodes.size()); ++ni) {
            if (!perNodeMaps[ni].contains(key)) {
                allPresent = false;
                drow.nodeValues.append(QStringLiteral("(MISSING)"));
                diff = true;
            } else {
                const QString val = perNodeMaps[ni].value(key);
                drow.nodeValues.append(val);
                if (!hasBaseline) {
                    baseline = val;
                    hasBaseline = true;
                } else if (val != baseline) {
                    diff = true;
                }
            }
        }
        if (!allPresent && int(nodes.size()) > 1)
            diff = true;
        drow.hasDrift = diff;
        if (diff)
            ++report.driftedKeys;
        else
            ++report.consistentKeys;
        report.rows.push_back(std::move(drow));
    }
    report.totalKeys = int(report.rows.size());
    return report;
}

QString formatClusterDriftMarkdown(const ClusterDriftReport &report, bool onlyDrifted) {
    QStringList lines;
    QStringList header{mdCell(report.keyColumn), QStringLiteral("Status")};
    for (const QString &lbl : report.nodeLabels)
        header.append(mdCell(lbl));
    lines.append(QStringLiteral("| ") + header.join(QStringLiteral(" | ")) + QStringLiteral(" |"));
    QStringList sep;
    sep.reserve(int(header.size()));
    for (int i = 0; i < int(header.size()); ++i)
        sep.append(QStringLiteral("---"));
    lines.append(QStringLiteral("| ") + sep.join(QStringLiteral(" | ")) + QStringLiteral(" |"));
    for (const auto &row : report.rows) {
        if (onlyDrifted && !row.hasDrift)
            continue;
        QStringList cells{mdCell(row.key), row.hasDrift ? QStringLiteral("DRIFT") : QStringLiteral("OK")};
        for (const QString &v : row.nodeValues)
            cells.append(mdCell(v));
        lines.append(QStringLiteral("| ") + cells.join(QStringLiteral(" | ")) + QStringLiteral(" |"));
    }
    return lines.join(QLatin1Char('\n'));
}

QString formatClusterDriftCsv(const ClusterDriftReport &report, bool onlyDrifted) {
    QStringList lines;
    QStringList header{csvCell(report.keyColumn), QStringLiteral("_status")};
    for (const QString &lbl : report.nodeLabels)
        header.append(csvCell(lbl));
    lines.append(header.join(QLatin1Char(',')));
    for (const auto &row : report.rows) {
        if (onlyDrifted && !row.hasDrift)
            continue;
        QStringList cells{csvCell(row.key), row.hasDrift ? QStringLiteral("DRIFT") : QStringLiteral("OK")};
        for (const QString &v : row.nodeValues)
            cells.append(csvCell(v));
        lines.append(cells.join(QLatin1Char(',')));
    }
    return lines.join(QLatin1Char('\n'));
}

} // namespace quesail
