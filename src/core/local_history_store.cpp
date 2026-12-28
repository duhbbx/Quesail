// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/local_history_store.hpp"
#include "quesail/i18n.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUuid>
#include <algorithm>
#include <vector>

namespace quesail {
namespace {

QString defaultHistoryDir() {
    const QString base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    return QDir(base).filePath(QStringLiteral("local-history"));
}

QString hashContentSha256(const QString &content) {
    return QString::fromLatin1(
        QCryptographicHash::hash(content.toUtf8(), QCryptographicHash::Sha256).toHex());
}

int countLines(const QString &text) {
    if (text.isEmpty())
        return 0;
    return text.count(QLatin1Char('\n')) + 1;
}

QString triggerToKey(LocalHistoryTrigger trigger) {
    switch (trigger) {
    case LocalHistoryTrigger::AutoEdit: return QStringLiteral("auto");
    case LocalHistoryTrigger::BeforeRun: return QStringLiteral("before_run");
    case LocalHistoryTrigger::ManualSave: return QStringLiteral("manual_save");
    case LocalHistoryTrigger::NamedCheckpoint: return QStringLiteral("checkpoint");
    case LocalHistoryTrigger::BeforeRestore: return QStringLiteral("before_restore");
    }
    return QStringLiteral("auto");
}

LocalHistoryTrigger triggerFromKey(const QString &key) {
    if (key == QLatin1String("before_run")) return LocalHistoryTrigger::BeforeRun;
    if (key == QLatin1String("manual_save")) return LocalHistoryTrigger::ManualSave;
    if (key == QLatin1String("checkpoint")) return LocalHistoryTrigger::NamedCheckpoint;
    if (key == QLatin1String("before_restore")) return LocalHistoryTrigger::BeforeRestore;
    return LocalHistoryTrigger::AutoEdit;
}

QString clampSnapshotContent(const QString &content) {
    const QByteArray utf8 = content.toUtf8();
    if (utf8.size() <= LocalHistoryStore::kMaxSnapshotBytes)
        return content;
    int end = LocalHistoryStore::kMaxSnapshotBytes;
    while (end > 0 && (static_cast<unsigned char>(utf8.at(end)) & 0xC0) == 0x80)
        --end;
    return QString::fromUtf8(utf8.constData(), end);
}

} // namespace

LocalHistoryStore::LocalHistoryStore(const QString &storageDir)
    : storageDir_(storageDir.trimmed().isEmpty() ? defaultHistoryDir() : storageDir.trimmed()) {}

QString LocalHistoryStore::filePathForDocument(const QString &documentKey) const {
    const QString keyHash = QString::fromLatin1(
        QCryptographicHash::hash(documentKey.toUtf8(), QCryptographicHash::Sha256).toHex());
    return QDir(storageDir_).filePath(keyHash + QStringLiteral(".json"));
}

bool LocalHistoryStore::saveEntries(const QString &documentKey,
                                    const QVector<LocalHistoryEntry> &entries) const {
    QDir dir(storageDir_);
    if (!dir.exists() && !dir.mkpath(QStringLiteral(".")))
        return false;

    QJsonArray arr;
    for (int i = 0; i < entries.size(); ++i) {
        const auto &e = entries.at(i);
        QJsonObject obj;
        obj.insert(QStringLiteral("id"), e.id);
        obj.insert(QStringLiteral("documentKey"), e.documentKey);
        obj.insert(QStringLiteral("label"), e.label);
        obj.insert(QStringLiteral("trigger"), triggerToKey(e.trigger));
        obj.insert(QStringLiteral("timestampMs"), double(e.timestampMs));
        obj.insert(QStringLiteral("contentHash"), e.contentHash);
        obj.insert(QStringLiteral("content"), e.content);
        obj.insert(QStringLiteral("lineCount"), e.lineCount);
        arr.append(obj);
    }
    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("documentKey"), documentKey);
    root.insert(QStringLiteral("entries"), arr);

    QSaveFile file(filePathForDocument(documentKey));
    if (!file.open(QIODevice::WriteOnly))
        return false;
    const QByteArray payload = QJsonDocument(root).toJson(QJsonDocument::Compact);
    if (file.write(payload) != payload.size())
        return false;
    return file.commit();
}

bool LocalHistoryStore::recordSnapshot(const QString &documentKey,
                                       const QString &content,
                                       LocalHistoryTrigger trigger,
                                       const QString &label,
                                       qint64 nowEpochMs) {
    const QString key = documentKey.trimmed();
    if (key.isEmpty())
        return false;

    const QString bounded = clampSnapshotContent(content);
    const QString hash = hashContentSha256(bounded);
    QVector<LocalHistoryEntry> entries = listSnapshots(key);

    if (!entries.isEmpty()) {
        const auto &latest = entries.first();
        const bool sameContent = (latest.contentHash == hash);
        const bool isNamedCheckpoint = (trigger == LocalHistoryTrigger::NamedCheckpoint && !label.trimmed().isEmpty());
        if (sameContent && !isNamedCheckpoint)
            return false;
    }

    LocalHistoryEntry entry;
    entry.id = QUuid::createUuid().toString(QUuid::Id128);
    entry.documentKey = key;
    entry.label = label.trimmed().left(120);
    entry.trigger = trigger;
    entry.timestampMs = nowEpochMs >= 0 ? nowEpochMs : QDateTime::currentMSecsSinceEpoch();
    entry.contentHash = hash;
    entry.content = bounded;
    entry.lineCount = countLines(bounded);

    entries.prepend(std::move(entry));
    while (entries.size() > kMaxSnapshotsPerDocument)
        entries.removeLast();

    return saveEntries(key, entries);
}

QVector<LocalHistoryEntry> LocalHistoryStore::listSnapshots(const QString &documentKey) const {
    QVector<LocalHistoryEntry> out;
    const QString key = documentKey.trimmed();
    if (key.isEmpty())
        return out;
    QFile file(filePathForDocument(key));
    if (!file.open(QIODevice::ReadOnly))
        return out;
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return out;
    const QJsonArray arr = doc.object().value(QStringLiteral("entries")).toArray();
    out.reserve(arr.size());
    for (int i = 0; i < arr.size(); ++i) {
        const QJsonObject obj = arr.at(i).toObject();
        LocalHistoryEntry e;
        e.id = obj.value(QStringLiteral("id")).toString();
        e.documentKey = obj.value(QStringLiteral("documentKey")).toString();
        e.label = obj.value(QStringLiteral("label")).toString();
        e.trigger = triggerFromKey(obj.value(QStringLiteral("trigger")).toString());
        e.timestampMs = static_cast<qint64>(obj.value(QStringLiteral("timestampMs")).toDouble());
        e.contentHash = obj.value(QStringLiteral("contentHash")).toString();
        e.content = obj.value(QStringLiteral("content")).toString();
        e.lineCount = obj.value(QStringLiteral("lineCount")).toInt();
        if (!e.id.isEmpty())
            out.append(std::move(e));
    }
    return out;
}

bool LocalHistoryStore::deleteSnapshot(const QString &documentKey, const QString &id) {
    QVector<LocalHistoryEntry> entries = listSnapshots(documentKey);
    int removed = 0;
    for (int i = entries.size() - 1; i >= 0; --i) {
        if (entries.at(i).id == id) {
            entries.removeAt(i);
            ++removed;
        }
    }
    if (removed == 0)
        return false;
    return saveEntries(documentKey.trimmed(), entries);
}

bool LocalHistoryStore::clearDocument(const QString &documentKey) {
    const QString key = documentKey.trimmed();
    if (key.isEmpty())
        return false;
    QFile file(filePathForDocument(key));
    if (!file.exists())
        return true;
    return file.remove();
}

LocalHistoryStore &globalLocalHistoryStore() {
    static LocalHistoryStore instance;
    return instance;
}

QString localHistoryTriggerLabel(LocalHistoryTrigger trigger) {
    switch (trigger) {
    case LocalHistoryTrigger::AutoEdit: return quesail::trText(QStringLiteral("自动快照"));
    case LocalHistoryTrigger::BeforeRun: return quesail::trText(QStringLiteral("执行前"));
    case LocalHistoryTrigger::ManualSave: return quesail::trText(QStringLiteral("手动保存"));
    case LocalHistoryTrigger::NamedCheckpoint: return quesail::trText(QStringLiteral("命名快照"));
    case LocalHistoryTrigger::BeforeRestore: return quesail::trText(QStringLiteral("恢复前备份"));
    }
    return quesail::trText(QStringLiteral("快照"));
}

LocalHistoryDiffResult computeLocalHistoryDiff(const QString &oldText,
                                               const QString &newText,
                                               int maxLines) {
    LocalHistoryDiffResult result;
    const QStringList oldLines = oldText.isEmpty() ? QStringList() : oldText.split(QLatin1Char('\n'));
    const QStringList newLines = newText.isEmpty() ? QStringList() : newText.split(QLatin1Char('\n'));

    const int n = oldLines.size();
    const int m = newLines.size();

    // Trim common prefix and suffix first for speed and minimal DP size.
    int prefix = 0;
    while (prefix < n && prefix < m && oldLines.at(prefix) == newLines.at(prefix))
        ++prefix;
    int suffix = 0;
    while (suffix < (n - prefix) && suffix < (m - prefix) &&
           oldLines.at(n - 1 - suffix) == newLines.at(m - 1 - suffix)) {
        ++suffix;
    }

    auto appendLine = [&](LocalHistoryDiffKind kind, int oLine, int nLine, const QString &text) {
        if (result.lines.size() >= maxLines) {
            result.truncated = true;
            return;
        }
        result.lines.append({kind, oLine, nLine, text});
        if (kind == LocalHistoryDiffKind::Added)
            ++result.addedCount;
        else if (kind == LocalHistoryDiffKind::Removed)
            ++result.removedCount;
    };

    for (int i = 0; i < prefix; ++i)
        appendLine(LocalHistoryDiffKind::Context, i + 1, i + 1, oldLines.at(i));

    const int midOld = n - prefix - suffix;
    const int midNew = m - prefix - suffix;
    constexpr int kMaxDpCells = 600000;

    if (midOld == 0 && midNew == 0) {
        // Identical
    } else if (midOld == 0) {
        for (int j = 0; j < midNew; ++j)
            appendLine(LocalHistoryDiffKind::Added, -1, prefix + j + 1, newLines.at(prefix + j));
    } else if (midNew == 0) {
        for (int i = 0; i < midOld; ++i)
            appendLine(LocalHistoryDiffKind::Removed, prefix + i + 1, -1, oldLines.at(prefix + i));
    } else if (qint64(midOld) * qint64(midNew) > kMaxDpCells) {
        // Bounded fallback for very large edits.
        for (int i = 0; i < midOld; ++i)
            appendLine(LocalHistoryDiffKind::Removed, prefix + i + 1, -1, oldLines.at(prefix + i));
        for (int j = 0; j < midNew; ++j)
            appendLine(LocalHistoryDiffKind::Added, -1, prefix + j + 1, newLines.at(prefix + j));
    } else {
        const int cols = midNew + 1;
        std::vector<int> dp(size_t(midOld + 1) * size_t(cols), 0);
        for (int i = midOld - 1; i >= 0; --i) {
            for (int j = midNew - 1; j >= 0; --j) {
                if (oldLines.at(prefix + i) == newLines.at(prefix + j))
                    dp[size_t(i) * size_t(cols) + size_t(j)] = dp[size_t(i + 1) * size_t(cols) + size_t(j + 1)] + 1;
                else
                    dp[size_t(i) * size_t(cols) + size_t(j)] =
                        std::max(dp[size_t(i + 1) * size_t(cols) + size_t(j)],
                                 dp[size_t(i) * size_t(cols) + size_t(j + 1)]);
            }
        }
        int i = 0;
        int j = 0;
        while (i < midOld && j < midNew) {
            if (oldLines.at(prefix + i) == newLines.at(prefix + j)) {
                appendLine(LocalHistoryDiffKind::Context, prefix + i + 1, prefix + j + 1, oldLines.at(prefix + i));
                ++i;
                ++j;
            } else if (dp[size_t(i + 1) * size_t(cols) + size_t(j)] >= dp[size_t(i) * size_t(cols) + size_t(j + 1)]) {
                appendLine(LocalHistoryDiffKind::Removed, prefix + i + 1, -1, oldLines.at(prefix + i));
                ++i;
            } else {
                appendLine(LocalHistoryDiffKind::Added, -1, prefix + j + 1, newLines.at(prefix + j));
                ++j;
            }
        }
        while (i < midOld) {
            appendLine(LocalHistoryDiffKind::Removed, prefix + i + 1, -1, oldLines.at(prefix + i));
            ++i;
        }
        while (j < midNew) {
            appendLine(LocalHistoryDiffKind::Added, -1, prefix + j + 1, newLines.at(prefix + j));
            ++j;
        }
    }

    for (int s = 0; s < suffix; ++s) {
        const int oIdx = n - suffix + s;
        const int nIdx = m - suffix + s;
        appendLine(LocalHistoryDiffKind::Context, oIdx + 1, nIdx + 1, oldLines.at(oIdx));
    }

    return result;
}

} // namespace quesail
