// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QHash>
#include <QJsonObject>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

enum class KeymapPreset { Default, DataGrip, VSCode, Navicat, Emacs, DBeaver, Custom };

QString keymapPresetKey(KeymapPreset preset);
KeymapPreset keymapPresetFromKey(const QString &key);
QString keymapPresetLabel(KeymapPreset preset);

struct ShortcutBinding {
    QString actionId;
    QString actionLabel;
    QString category;
    QString sequence;
};

struct KeymapProfile {
    KeymapPreset preset = KeymapPreset::Default;
    QVector<ShortcutBinding> bindings;
};

/// Returns the built-in shortcut profile for `preset` (falling back to Default bindings for Custom).
KeymapProfile builtinKeymapProfile(KeymapPreset preset);

/// Detects duplicate non-empty shortcut sequences across bindings: `(normalizedSequence, actionIds)`.
QVector<QPair<QString, QStringList>> findShortcutConflicts(const KeymapProfile &profile);

/// Serializes `profile` to a JSON object suitable for export/import.
QJsonObject keymapProfileToJson(const KeymapProfile &profile);

/// Deserializes a `KeymapProfile` from JSON, preserving known action metadata.
KeymapProfile keymapProfileFromJson(const QJsonObject &obj);

enum class VimMode { Normal, Insert, PendingReplace };
struct VimKeyOutcome {
    bool handled = false;
    VimMode nextMode = VimMode::Normal;
    QString newText;
    int newCursorPos = 0;
};
VimKeyOutcome applyVimNormalKey(const QString &text,
                                int cursorPos,
                                VimMode currentMode,
                                const QString &keyText,
                                bool escapePressed = false);

struct ShortcutAssignmentResult {
    bool updated = false;
    QStringList clearedConflictingActions;
};

ShortcutAssignmentResult assignShortcutResolvingConflict(KeymapProfile &profile,
                                                         const QString &actionId,
                                                         const QString &newSequence,
                                                         bool clearConflicts = true);

QString normalizeShortcutSequenceInput(const QString &rawSequence);
QString defaultCopyCellValueShortcut(bool macOs = false);

QString formatActionTooltipWithActiveShortcut(const QString &actionLabel,
                                              const KeymapProfile &activeProfile,
                                              const QString &actionId);
bool isAltGrPrintableConflictSequence(const QString &sequence);
bool isAllowedCustomActionShortcut(const QString &sequence,
                                   bool allowCtrlEnter = true,
                                   bool allowEscape = true);
QHash<QString, QString> defaultDialogAndCopyShortcuts(
    bool macOs = false,
    const QString &defaultCopyFormat = QStringLiteral("tsv"));
QStringList redoShortcutsForPreset(const QString &presetId, bool isMacOs = false);
bool unbindActionShortcut(QHash<QString, QString> &shortcutMap, const QString &actionId);
bool shouldAllowGlobalShortcutInMode(const QString &sequence,
                                    bool vimNormalMode,
                                    bool inMapOrSecondaryPane);

} // namespace quesail
