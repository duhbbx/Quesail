#pragma once

#include "chrome_buttons.hpp"
#include "quesail/connection_archive.hpp"
#include "quesail/types.hpp"
#include <QObject>
#include <QPointer>
#include <QStringList>
#include <functional>
#include <optional>

quesail::WorkspaceProfiles parseOpenSshConfigData(const QByteArray &data, const QString &baseDir, QStringList &issues);

class QWidget;
class ConnectionDialog;
class MetadataController;

namespace quesail::ui::connectionForm {
class PasswordInput;
}

class ConnectionPasswordDialog final : public quesail::ui::Dialog {
    Q_OBJECT

public:
    struct PromptSpec {
        QString windowTitle;
        QString subtitle;
        QString host;
        QString port;
        QString user;
        QString passwordLabel;
        QString placeholder;
        QString rememberLabel;
        bool defaultRemember = false;
    };

    ConnectionPasswordDialog(const quesail::ConnectionProfile &profile,
                             bool allowRemember,
                             QWidget *parent = nullptr);
    ConnectionPasswordDialog(const quesail::ConnectionProfile &profile,
                             const PromptSpec &spec,
                             bool allowRemember,
                             QWidget *parent = nullptr);

    QString password() const;
    bool rememberPassword() const;

private:
    quesail::ui::connectionForm::PasswordInput *passwordInput_ = nullptr;
    quesail::ui::CheckBox *rememberCheck_ = nullptr;
    bool allowRemember_ = false;
};

namespace quesail {
class ProfileStore;
class QueryService;
}

class ConnectionController final : public QObject {
    Q_OBJECT

public:
    struct WorkspaceAccess {
        std::function<QVector<quesail::ConnectionGroup>()> groups;
        std::function<bool()> closingTabs;
        std::function<bool(const QString &)> prepareEdit;
        std::function<void(quesail::DatabaseKind, std::function<void(QString)>, bool)> openDrivers;
        std::function<QVector<quesail::ConnectionProject>()> projects;
        std::function<QString()> activeProjectId;
    };

    ConnectionController(quesail::QueryService &, const quesail::ProfileStore &,
                         QVector<quesail::ConnectionProfile> &, QString storePath,
                         WorkspaceAccess, QWidget *owner);

    void create(const QString &groupId);
    void createFromDraft(const quesail::ConnectionProfile &draft);
    void createLocalDatabase(const QString &groupId);
    void view(const QString &id);
    void edit(const QString &id);
    void duplicate(const QString &id);
    void prepareDuplicate(quesail::ConnectionProfile &) const;
    void importConnections();
    void importThirdPartyConnections();
    void importOpenSshConfig();
    void exportConnections(const QString& preferredId = {});
    enum class RememberedSecretKind {
        DatabasePassword,
        SshPassword,
        SshPassphrase,
        HttpPassword,
        ProxyPassword,
        DamengKeystorePassword,
    };

    bool promptPassword(quesail::ConnectionProfile &, bool notifyOnUnlock = true);
    bool prepareSilentCredentials(quesail::ConnectionProfile &);
    bool persistRememberedPassword(quesail::ConnectionProfile &);
    bool persistRememberedSecret(quesail::ConnectionProfile &, RememberedSecretKind kind);
    bool updateSavedDatabasePassword(const QString &profileId,
                                     const QString &newPassword,
                                     bool *externalSourceNoticeOut = nullptr);
    std::optional<quesail::ConnectionProfile> authenticatedProfile(const QString &id);
    quesail::SshEnvironment sshEnvironment(const quesail::ConnectionProfile &) const;
    void setSshDefaults(const quesail::SshSessionOptions &defaults) { sshDefaults_ = defaults; }
    void attachMetadataController(MetadataController &metadata);

signals:
    void connectionSaved(const QString &id, bool edited, bool endpointChanged);
    void credentialsPersisted(const QString &id);
    void connectionsImported(QVector<quesail::ConnectionGroup> groups);
    void statusChanged(const QString &message);

private:
    enum class Mode { Create, Edit, Duplicate };
    void open(Mode, const QString &id, const QString &groupId = {});
    void runDialog(const quesail::ConnectionProfile &original, bool editing, const QString &id);
    bool resolveSshRoute(quesail::ConnectionProfile &, bool credentials);
    bool trustSshHop(const QString &id, const QString &key);

    quesail::QueryService &service_;
    const quesail::ProfileStore &store_;
    QVector<quesail::ConnectionProfile> &profiles_;
    const QString storePath_;
    WorkspaceAccess workspace_;
    QWidget *owner_;
    QPointer<ConnectionDialog> dialog_;
    quesail::SshSessionOptions sshDefaults_;
    bool archiveBusy_ = false;
};
