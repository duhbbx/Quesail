#pragma once

#include <QColor>
#include <QList>
#include <QPair>
#include <QRegularExpression>
#include <QString>
#include <QTextBlock>
#include <QTextEdit>
#include <QVector>

namespace quesail::ui {

inline constexpr int kMaxSshSemanticLineChars = 4096;
inline constexpr int kSshSemanticDebounceMs = 35;

enum class SshSemanticRole {
    Error,
    Warning,
    Info,
    Debug,
    Success,
    Timestamp,
    IpAddress,
    Code,
    Keyword
};

struct SshTerminalSemanticColors {
    QString error;
    QString warning;
    QString info;
    QString debug;
    QString success;
    QString timestamp;
    QString ipAddress;
    QString code;
    QString keyword;
};

struct SshTerminalThemeSpec {
    QString id;
    QString name;
    bool isDark = true;
    QString background;
    QString foreground;
    QString cursor;
    QString selectionBg;
    QString selectionFg;
    QVector<QString> ansiPalette; // 16 entries (0..7 normal, 8..15 bright)
    SshTerminalSemanticColors semantic;
};

struct SshSemanticHighlightRule {
    QString id;
    QString pattern;
    bool caseSensitive = false;
    SshSemanticRole role = SshSemanticRole::Info;
    bool bold = false;
};

struct SshSemanticPresetSpec {
    QString id;
    QString name;
    QString description;
    QVector<SshSemanticHighlightRule> rules;
};

struct CompiledSshSemanticRule {
    SshSemanticHighlightRule rule;
    QRegularExpression regex;
};

/**
 * Loads and returns all built-in SSH terminal color themes (8+ themes from ssh_terminal_themes.json,
 * with Quesail light/dark dynamically synced to active Quesail theme tokens).
 */
QVector<SshTerminalThemeSpec> availableSshTerminalThemes();

/**
 * Looks up a terminal color theme by id (falls back to active Quesail dark/light theme).
 */
SshTerminalThemeSpec sshTerminalThemeById(const QString &id);

/**
 * Returns all built-in semantic output highlight rule presets (4+ presets).
 */
QVector<SshSemanticPresetSpec> availableSshSemanticPresets();

/**
 * Looks up a semantic preset by id (empty preset if "none" or unknown).
 */
SshSemanticPresetSpec sshSemanticPresetById(const QString &id);

/**
 * Compiles preset rules plus optional user custom regex rules into bounded QRegularExpression objects.
 */
QVector<CompiledSshSemanticRule> compileSshSemanticRules(
    const QString &presetId,
    const QVector<SshSemanticHighlightRule> &customRules = {});

/**
 * Resolves the QColor for a semantic role inside @p theme.
 */
QColor resolveSshSemanticColor(const SshTerminalThemeSpec &theme, SshSemanticRole role);

/**
 * Scans ONLY the provided visible blocks (each capped at <= 4 KB / kMaxSshSemanticLineChars)
 * and produces ExtraSelections colored by @p theme.
 */
QList<QTextEdit::ExtraSelection> computeVisibleSemanticHighlights(
    const QVector<QTextBlock> &visibleBlocks,
    const SshTerminalThemeSpec &theme,
    const QVector<CompiledSshSemanticRule> &compiledRules,
    int maxSelections = 1500);

} // namespace quesail::ui
