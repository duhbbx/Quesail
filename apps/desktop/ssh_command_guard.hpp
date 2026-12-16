#pragma once

#include "quesail/connection_options.hpp"

#include <QByteArray>
#include <QRegularExpression>
#include <QString>
#include <QVector>
#include <optional>

namespace quesail::ui {

enum class SshGuardAction {
    Allow,
    Warn,
    Confirm,
    Block
};

enum class SshRuleSeverity {
    Medium,
    High,
    Critical
};

struct SshCommandRule {
    QString id;
    QString name;
    QString pattern;
    SshRuleSeverity severity = SshRuleSeverity::High;
    bool caseSensitive = false;
    bool enabled = true;
    QString description;
    std::optional<SshGuardAction> devAction;
    std::optional<SshGuardAction> testAction;
    std::optional<SshGuardAction> prodAction;
};

struct SshGuardMatch {
    QString ruleId;
    QString ruleName;
    QString description;
    SshRuleSeverity severity = SshRuleSeverity::High;
    SshGuardAction action = SshGuardAction::Allow;
    QString matchedSnippet;
    int lineNumber = 1;
};

struct SshGuardEvaluation {
    SshGuardAction action = SshGuardAction::Allow;
    bool silencedByAlternateScreen = false;
    bool isMultiLine = false;
    QVector<SshGuardMatch> matches;
    QString summary;
};

/**
 * Configurable high-risk SSH command guard evaluating single-line Enter submissions
 * and multi-line pastes according to SshEnvironment policy tiers while remaining silent
 * when the terminal is running an alternate-screen full-screen TUI (vim/top/htop/less).
 */
class SshCommandGuard final {
public:
    SshCommandGuard();

    void setRules(const QVector<SshCommandRule> &rules);
    QVector<SshCommandRule> rules() const { return rules_; }
    void resetDefaultRules();

    bool loadRulesJson(const QByteArray &jsonBytes, QString *errorOut = nullptr);
    QByteArray exportRulesJson() const;

    SshGuardEvaluation evaluateInput(const QString &input,
                                     quesail::SshEnvironment env,
                                     bool alternateScreen = false) const;

    static QVector<SshCommandRule> defaultRules();
    static SshGuardAction resolveActionForEnvironment(const SshCommandRule &rule,
                                                      quesail::SshEnvironment env);
    static QString actionLabel(SshGuardAction action);
    static QString severityLabel(SshRuleSeverity severity);
    static QString extractCommandFromPromptLine(const QString &screenLine);

private:
    struct CompiledRule {
        SshCommandRule rule;
        QRegularExpression regex;
    };

    void rebuildCompiled();

    QVector<SshCommandRule> rules_;
    QVector<CompiledRule> compiled_;
};

} // namespace quesail::ui
