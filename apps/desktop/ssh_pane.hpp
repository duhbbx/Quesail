#pragma once

#include "quesail/types.hpp"
#include "workspace_pane.hpp"
#include <functional>

namespace quesail::ui {
class EnvWatermarkOverlay;
}

class QSplitter;
enum class SshCursorStyle;

enum class SshViewMode : int { TerminalOnly = 0, SftpOnly = 1, LegacyAll = 2 };

class SshPane final : public WorkspacePane {
public:
    using TrustHostKey = std::function<bool(const QString&, const QString&)>;
    using RequestSplit = std::function<void(SshPane*, Qt::Orientation)>;
    using ResolveProfile = std::function<std::optional<quesail::ConnectionProfile>()>;
    SshPane(quesail::ConnectionProfile, int sessionNumber, TrustHostKey, std::function<void()>,
            RequestSplit = {}, bool split = false,
            QWidget *parent = nullptr, bool connectNow = true, ResolveProfile = {},
            SshViewMode viewMode = SshViewMode::LegacyAll);
    ~SshPane() override;
    QJsonObject sessionState() const override;
    void restoreView(const QJsonObject &);
    void disconnectHost();
    void disconnectSession();
    void reconnectHost();
    void setCursorAppearance(SshCursorStyle, bool blinking);
    bool connected() const;
    bool active() const;
    int sessionNumber() const { return sessionNumber_; }
    SshViewMode viewMode() const { return viewMode_; }
    QString tabTitle(const QString &profileName) const;
    QList<SshPane*> sessions();
    void addSplit(SshPane*, Qt::Orientation);
    void closeSplit();
    bool usesProfile(const QString &id) const;
    void showTab(int index);

    quesail::ui::EnvWatermarkOverlay *watermarkOverlay() const;

private:
    class State;
    int sessionNumber_;
    QSplitter *splitter_;
    bool split_;
    SshViewMode viewMode_ = SshViewMode::LegacyAll;
    std::unique_ptr<State> state_;
};
