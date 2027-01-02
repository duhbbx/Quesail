#pragma once
#include "components.hpp"
#include "connection_options_editor.hpp"
#include "quesail/query_service.hpp"
#include <QLabel>
#include <QFormLayout>
#include <QStackedWidget>
#include <QTabWidget>
#include <QMap>

class QTreeWidget;
class ConnectionStatusLabel;
class LocalDatabaseCreatePanel;
namespace quesail::ui { class ConnectionTransportTester; }

// A draft wizard: testing creates an isolated connection; saving never connects.
class ConnectionDialog final : public quesail::ui::Dialog {
public:
    enum { ManageDrivers = 2 };
    static QSet<quesail::DatabaseKind> favoriteDrivers();
    static void setFavoriteDrivers(const QSet<quesail::DatabaseKind> &kinds);
    static bool toggleFavoriteDriver(quesail::DatabaseKind kind);
    quesail::DatabaseKind driverKind() const { return kind_; }
    bool autoDownloadDriver() const { return autoDownloadDriver_; }
    void resumeAfterDriverManagement(const QString& jar);
    ConnectionDialog(const quesail::ConnectionProfile&,bool editing,const QVector<quesail::ConnectionGroup>&,quesail::QueryService&,QWidget* parent=nullptr,bool chooseTypeFirst=false,bool readOnlyView=false);
    quesail::ConnectionProfile profile() const;
    void setSshDefaults(const quesail::SshSessionOptions &);
    void configureSshRoutes(const QVector<quesail::ConnectionProfile> &, const QString &id,
        std::function<bool(quesail::ConnectionProfile &, bool)>,
        std::function<bool(const QString &, const QString &)>);
    void reject() override;
private:
    QLineEdit* mongoAuthDatabase_ = nullptr;
    quesail::ConnectionProfile original_;
    QVector<quesail::ConnectionGroup> groups_;
    quesail::QueryService& service_;
    QString testId_, databaseListId_;
    std::optional<quesail::ConnectionProfile> testedProfile_, databaseListProfile_;
    bool testing_=false,editing_=false,driverReady_=false,readOnlyView_=false,readOnlySupported_=false,autoDownloadDriver_=false;
    quesail::DatabaseKind kind_=quesail::DatabaseKind::Unknown;
    quesail::DatabaseKind pendingKind_=quesail::DatabaseKind::Unknown;
    QMap<int,quesail::ConnectionProfile> drafts_;
    quesail::ui::TextInput *name_,*host_,*database_,*initialDatabase_,*user_,*password_;
    quesail::ui::Select *version_,*group_,*environment_=nullptr,*oceanBaseMode_,*h2Mode_;
    quesail::ui::NumberInput* port_;
    quesail::ui::CheckBox *tls_,*readOnly_,*passwordless_;
    quesail::ui::Button *redisUri_, *generalDatabases_, *initialDatabases_, *jdbcUriFillBtn_ = nullptr, *parseJdbcUrlBtn_ = nullptr;
    quesail::ui::Select *jdbcMode_ = nullptr, *sqlDialect_ = nullptr;
    QWidget *jdbcUrlRow_ = nullptr;
    quesail::ui::MultiLineInput *jdbcUrl_ = nullptr;
    quesail::ui::Select *redisMode_;
    quesail::ui::TextInput *redisMaster_, *redisSeeds_, *redisSentinelUser_, *redisSentinelPassword_;
    quesail::ui::CheckBox *redisSentinelAuth_;
    quesail::ui::PushButton *browse_,*test_,*back_,*save_,*cancel_=nullptr,*drivers_,*next_=nullptr;
    QLabel *badge_,*title_,*driverNote_,*databaseLabel_;
    ConnectionStatusLabel* result_;
    QWidget *generalPage_,*advancedPage_,*databasePage_,*sslPage_,*path_,*endpoint_;
    ConnectionOptionsEditor* extra_=nullptr;
    quesail::ui::ConnectionTransportTester* transportTester_=nullptr;
    quesail::SshSessionOptions sshDefaults_;
    QWidget* oracleIdentity_;
    QStackedWidget* pages_;
    QWidget *picker_=nullptr,*settings_=nullptr;
    QTabWidget* tabs_;
    QFormLayout *general_, *credentials_;
    quesail::ui::Select *sshEnvironment_=nullptr;
    QWidget *environmentField_ = nullptr;
    quesail::ui::Button *envDevBtn_ = nullptr, *envTestBtn_ = nullptr, *envProdBtn_ = nullptr;
    QLabel *environmentPolicyHint_ = nullptr;
    quesail::ui::PushButton *editSshRoute_=nullptr,*cloudSecretButton_=nullptr;
    QLabel *cloudSecretStatus_=nullptr,*oceanBaseTenantHint_=nullptr;
    QWidget *cloudSecretRow_=nullptr;
    quesail::CloudAuthSpec cloudAuth_;
    quesail::SecretReference secretRef_;
    QStringList sshJumpIds_;
    QVector<quesail::SshInlineJumpHop> sshInlineJumps_;
    QMap<QString, QString> sshRouteChoices_;
    QVector<quesail::SshPortForwardRule> sshPortForwards_;
    std::function<bool(quesail::ConnectionProfile &, bool)> resolveSshRoute_;
    std::function<bool(const QString &, const QString &)> trustSshHop_;

    QFormLayout *objectStorageForm_ = nullptr;
    quesail::ui::TextInput *storageRegion_ = nullptr, *storageBucket_ = nullptr, *storageCustomDomain_ = nullptr;
    quesail::ui::CheckBox *storageTls_ = nullptr, *storagePathStyle_ = nullptr, *storageIgnoreSsl_ = nullptr;

    QFormLayout *commForm_ = nullptr;
    quesail::ui::Select *commMode_ = nullptr, *serialDevice_ = nullptr,
        *commBaud_ = nullptr, *commDataBits_ = nullptr, *commStopBits_ = nullptr,
        *commParity_ = nullptr, *commLineEnding_ = nullptr;
    QWidget *serialDeviceRow_ = nullptr;
    quesail::ui::CheckBox *commHexDisplay_ = nullptr;

    QFormLayout *kubeForm_ = nullptr;
    QWidget *kubeconfigRow_ = nullptr;
    quesail::ui::TextInput *kubeconfigPath_ = nullptr, *kubeNamespace_ = nullptr;
    quesail::ui::Select *kubeContext_ = nullptr;
    quesail::ui::CheckBox *kubeSkipTls_ = nullptr;

    QFormLayout *ldapForm_ = nullptr;
    quesail::ui::TextInput *ldapBaseDn_ = nullptr, *ldapFilter_ = nullptr;
    quesail::ui::CheckBox *ldapLdaps_ = nullptr, *ldapStartTls_ = nullptr, *ldapMaskSecrets_ = nullptr;

    QWidget *sshForwardPage_ = nullptr;
    QTreeWidget *sshForwardTree_ = nullptr;
    LocalDatabaseCreatePanel *localCreate_ = nullptr;
    quesail::Cancellation createCancel_;
    bool localCreated_ = false;

    void refreshSerialDevices();
    void refreshKubeContexts(bool notifyIfEmpty = false);
    void refreshSshForwardTable();
    void editSshForwardRule(int index);
    void editSshRoute();
    bool trustJumpHopHostKey(const QString &hopId, const QString &key);
    void updateSshRouteLabel();
    void updateEnvironmentPolicyHint();
    void selectEnvironmentTier(quesail::ConnectionEnvironment env);
    void updateCloudSecretSummary();
    void updateCredentialInputStates();
    void buildPicker();
    void buildSettings();
    void chooseDriver(quesail::DatabaseKind);
    void updateDriver();
    void showSettings();
    void showPicker();
    bool validate(bool requireName=true);
    bool promptMissingDriverIfNeeded(const quesail::ConnectionProfile&);
    void loadInitialDatabases();
    void applyReadOnlyView();
    void handleSaveClicked();
    void setTesting(bool);
    void runTransportTest(quesail::TransportTestKind kind);
    void setResult(const QString&, const QString& color = {});
    void applyJdbcUrlFill(const QString &rawUrl);
protected:
    void changeEvent(QEvent *event) override;
    friend struct ConnectionDialogScopeAccess;
};
