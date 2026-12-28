// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QString>
#include <QVector>

namespace quesail {

enum class LocalHistoryTrigger {
    AutoEdit,
    BeforeRun,
    ManualSave,
    NamedCheckpoint,
    BeforeRestore
};

struct LocalHistoryEntry {
    QString id;
    QString documentKey;
    QString label;
    LocalHistoryTrigger trigger = LocalHistoryTrigger::AutoEdit;
    qint64 timestampMs = 0;
    QString contentHash;
    QString content;
    int lineCount = 0;
};

enum class LocalHistoryDiffKind {
    Context,
    Added,
    Removed
};

struct LocalHistoryDiffLine {
    LocalHistoryDiffKind kind = LocalHistoryDiffKind::Context;
    int oldLine = -1;
    int newLine = -1;
    QString text;
};

struct LocalHistoryDiffResult {
    QVector<LocalHistoryDiffLine> lines;
    int addedCount = 0;
    int removedCount = 0;
    bool truncated = false;
};

class LocalHistoryStore {
public:
    explicit LocalHistoryStore(const QString &storageDir = {});

    QString storageDir() const { return storageDir_; }

    bool recordSnapshot(const QString &documentKey,
                        const QString &content,
                        LocalHistoryTrigger trigger,
                        const QString &label = {},
                        qint64 nowEpochMs = -1);

    QVector<LocalHistoryEntry> listSnapshots(const QString &documentKey) const;
    bool deleteSnapshot(const QString &documentKey, const QString &id);
    bool clearDocument(const QString &documentKey);

    static constexpr int kMaxSnapshotsPerDocument = 60;
    static constexpr int kMaxSnapshotBytes = 512 * 1024;

private:
    QString filePathForDocument(const QString &documentKey) const;
    bool saveEntries(const QString &documentKey, const QVector<LocalHistoryEntry> &entries) const;

    QString storageDir_;
};

LocalHistoryStore &globalLocalHistoryStore();
QString localHistoryTriggerLabel(LocalHistoryTrigger trigger);

LocalHistoryDiffResult computeLocalHistoryDiff(const QString &oldText,
                                               const QString &newText,
                                               int maxLines = 4000);

} // namespace quesail
