// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "types.hpp"

#include <QRegularExpression>
#include <QString>
#include <QStringList>

namespace quesail {

constexpr int kMaxServerMessages = 500;
constexpr qint64 kMaxServerMessageBytes = 256 * 1024;
constexpr int kMaxServerMessageChars = 4096;

inline QString normalizeServerMessageLine(QString message, bool allowEmpty = false) {
    message.replace(QStringLiteral("\r\n"), QStringLiteral("\n"))
           .replace(QLatin1Char('\r'), QLatin1Char('\n'));
    while (message.endsWith(QLatin1Char('\n')))
        message.chop(1);
    if (!allowEmpty && message.trimmed().isEmpty())
        return {};
    if (message.size() > kMaxServerMessageChars) {
        int cut = kMaxServerMessageChars - 1;
        if (cut > 0 && message.at(cut - 1).isHighSurrogate())
            --cut;
        message = message.left(cut) + QChar(0x2026);
    }
    return message;
}

inline QString stripSqlServerOdbcPrefix(QString message) {
    // Only strip known ODBC / SQL Server driver diagnostic chains so user
    // prefixes like "[LOG] ..." or "[ERROR] ..." are always preserved intact.
    static const QRegularExpression prefixRx(
        QStringLiteral("^((?:\\[Microsoft\\]|\\[unixODBC\\]|\\[DataDirect\\]|\\[FreeTDS\\]|\\[SQL Server\\]|\\[ODBC[^\\]]*\\])\\s*)+"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch match = prefixRx.match(message);
    if (match.hasMatch() && match.capturedLength() > 0) {
        const QString captured = match.captured(0);
        if (captured.contains(QStringLiteral("ODBC"), Qt::CaseInsensitive) ||
            captured.contains(QStringLiteral("Microsoft"), Qt::CaseInsensitive) ||
            captured.contains(QStringLiteral("SQL Server"), Qt::CaseInsensitive)) {
            message.remove(0, int(match.capturedLength()));
            return message.trimmed();
        }
    }
    return message;
}

inline QString formatPostgresNotice(const QString &severity,
                                    const QString &primary,
                                    const QString &detail,
                                    const QString &hint) {
    QStringList lines;
    const QString sev = severity.trimmed().toUpper();
    const QString head = primary.trimmed();
    if (!sev.isEmpty() && !head.isEmpty())
        lines << (sev + QStringLiteral(": ") + head);
    else if (!head.isEmpty())
        lines << head;
    if (!detail.trimmed().isEmpty())
        lines << (QStringLiteral("DETAIL: ") + detail.trimmed());
    if (!hint.trimmed().isEmpty())
        lines << (QStringLiteral("HINT: ") + hint.trimmed());
    return lines.join(QLatin1Char('\n'));
}

inline QString formatMySqlWarning(const QString &level,
                                  const QString &code,
                                  const QString &message) {
    const QString lvl = level.trimmed();
    const QString c = code.trimmed();
    const QString msg = message.trimmed();
    if (lvl.isEmpty() && c.isEmpty())
        return msg;
    if (c.isEmpty())
        return lvl + QStringLiteral(": ") + msg;
    if (lvl.isEmpty())
        return QStringLiteral("(") + c + QStringLiteral("): ") + msg;
    return lvl + QStringLiteral(" (") + c + QStringLiteral("): ") + msg;
}

struct ServerMessageBuffer {
    QStringList messages;
    qint64 totalBytes = 0;
    bool truncated = false;

    void clear() {
        messages.clear();
        totalBytes = 0;
        truncated = false;
    }

    bool append(QString message, bool allowEmpty = false) {
        message = normalizeServerMessageLine(std::move(message), allowEmpty);
        if (!allowEmpty && message.isEmpty())
            return true;
        if (int(messages.size()) >= kMaxServerMessages) {
            truncated = true;
            return false;
        }
        const qint64 cost = qint64(message.size()) * 2 + 32;
        if (totalBytes + cost > kMaxServerMessageBytes) {
            truncated = true;
            return false;
        }
        totalBytes += cost;
        messages.append(std::move(message));
        return true;
    }

    void applyTo(QueryResult &result) const {
        if (messages.isEmpty() && !truncated)
            return;
        qint64 bytes = 0;
        for (const QString &existing : result.serverMessages)
            bytes += qint64(existing.size()) * 2 + 32;
        for (const QString &msg : messages) {
            if (int(result.serverMessages.size()) >= kMaxServerMessages) {
                result.serverMessagesTruncated = true;
                return;
            }
            const qint64 cost = qint64(msg.size()) * 2 + 32;
            if (bytes + cost > kMaxServerMessageBytes) {
                result.serverMessagesTruncated = true;
                return;
            }
            bytes += cost;
            result.serverMessages.append(msg);
        }
        result.serverMessagesTruncated = result.serverMessagesTruncated || truncated;
    }
};

} // namespace quesail
