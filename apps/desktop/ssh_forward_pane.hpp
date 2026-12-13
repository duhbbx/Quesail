#pragma once

#include "quesail/types.hpp"
#include "workspace_pane.hpp"
#include <functional>

class SshPortForwardPane final : public WorkspacePane {
public:
    using SaveRulesCallback = std::function<void(const QString &profileId,
                                                   const QVector<quesail::SshPortForwardRule> &)>;
    explicit SshPortForwardPane(quesail::ConnectionProfile profile,
                                SaveRulesCallback saveRules = {},
                                QWidget *parent = nullptr);
    ~SshPortForwardPane() override;

    QJsonObject sessionState() const override;
    bool usesProfile(const QString &id) const;
    int ruleCount() const;
    int activeCount() const;

private:
    class State;
    std::unique_ptr<State> state_;
};
