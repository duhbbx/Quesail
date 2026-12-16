#pragma once

#include "quesail/ssh_network_profiles.hpp"

#include <QDialog>
#include <QVector>

class QEvent;
class QFrame;
class QLabel;
class QListWidget;
class QPlainTextEdit;
class QWidget;

namespace quesail::ui {
class Button;
class CheckBox;
class NumberInput;
class PushButton;
class Select;
class TextInput;
} // namespace quesail::ui

/// Desktop dialog for managing reusable SSH network profiles, diagnosing tunnel failures,
/// and inspecting shared SSH tunnel pool statistics without storing any secrets.
class SshNetworkProfilesDialog final : public QDialog {
    Q_OBJECT

public:
    explicit SshNetworkProfilesDialog(const QString &storeFilePath, QWidget *parent = nullptr);

    void setSharedTunnelPool(quesail::SshSharedTunnelPool *pool);
    QVector<quesail::SshNetworkProfile> profiles() const { return profiles_; }

protected:
    void changeEvent(QEvent *event) override;

private:
    void loadFromDiskAsync();
    void saveToDiskAsync();
    void applyLoadedProfiles(const QVector<quesail::SshNetworkProfile> &loaded, const QString &error);
    void onSaveCompleted(bool ok, const QString &error);

    void refreshProfileList(const QString &selectId = {});
    void loadSelectedProfileIntoForm();
    void commitFormToSelectedProfile();
    void setFormEnabled(bool enabled);

    void addProfile();
    void duplicateSelectedProfile();
    void deleteSelectedProfile();
    void browsePrivateKey();

    void runDiagnostics();
    void copyServerCheckCommand();
    void refreshPoolStatsLabel();
    void refreshThemeStyles();

    QString storeFilePath_;
    quesail::SshSharedTunnelPool *tunnelPool_ = nullptr;
    QVector<quesail::SshNetworkProfile> profiles_;
    int currentIndex_ = -1;
    bool busyIo_ = false;
    bool updatingForm_ = false;

    QFrame *listCard_ = nullptr;
    QFrame *editorCard_ = nullptr;
    QFrame *diagCard_ = nullptr;

    QLabel *securityBadge_ = nullptr;
    QLabel *statusBadge_ = nullptr;
    QListWidget *profileList_ = nullptr;
    quesail::ui::Button *addButton_ = nullptr;
    quesail::ui::Button *duplicateButton_ = nullptr;
    quesail::ui::Button *deleteButton_ = nullptr;

    quesail::ui::TextInput *nameEdit_ = nullptr;
    quesail::ui::Select *scopeSelect_ = nullptr;
    quesail::ui::TextInput *sshHostEdit_ = nullptr;
    quesail::ui::NumberInput *sshPortSpin_ = nullptr;
    quesail::ui::TextInput *sshUserEdit_ = nullptr;
    quesail::ui::Select *authModeSelect_ = nullptr;
    quesail::ui::TextInput *privateKeyEdit_ = nullptr;
    quesail::ui::Button *browseKeyButton_ = nullptr;
    quesail::ui::TextInput *jumpHostsEdit_ = nullptr;
    quesail::ui::TextInput *proxyCommandEdit_ = nullptr;
    quesail::ui::NumberInput *fixedLocalPortSpin_ = nullptr;
    quesail::ui::CheckBox *compressionCheck_ = nullptr;
    quesail::ui::NumberInput *keepAliveSpin_ = nullptr;
    quesail::ui::NumberInput *connectTimeoutSpin_ = nullptr;
    quesail::ui::CheckBox *bypassHostKeyCheck_ = nullptr;
    QLabel *hostKeyWarningLabel_ = nullptr;
    quesail::ui::PushButton *saveButton_ = nullptr;

    QPlainTextEdit *diagInputEdit_ = nullptr;
    quesail::ui::CheckBox *shellSucceededCheck_ = nullptr;
    quesail::ui::Button *diagnoseButton_ = nullptr;
    quesail::ui::Button *copyRepairCmdButton_ = nullptr;
    QLabel *diagResultBadge_ = nullptr;
    QString diagBadgeKind_;
    QPlainTextEdit *diagOutputEdit_ = nullptr;
    QPlainTextEdit *diagCommandEdit_ = nullptr;
    QLabel *poolStatsLabel_ = nullptr;
    quesail::ui::PushButton *closeButton_ = nullptr;
};
