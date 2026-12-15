#pragma once

#include "quesail/server_tools.hpp"
#include "quesail/ssh_session.hpp"
#include "quesail/types.hpp"
#include "workspace_pane.hpp"

#include <QVector>
#include <functional>
#include <memory>
#include <optional>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QStandardItemModel;
class QTabWidget;
class QTableView;
class QToolButton;

class ServerOpsPane final : public WorkspacePane {
    Q_OBJECT
public:
    using TrustHostKey = std::function<bool(const QString &, const QString &)>;
    using ResolveProfile = std::function<std::optional<quesail::ConnectionProfile>(const QString &)>;

    enum class FocusSection {
        Processes = 0,
        Systemd = 1,
        Nginx = 2,
        Docker = 3,
        Frp = 4,
        Dns = 5,
        Firewall = 6,
        Python = 7,
        Updates = 8,
        FileSearch = 9,
        Monitor = Processes
    };

    ServerOpsPane(QVector<quesail::ConnectionProfile> profiles,
                  ResolveProfile resolveProfile,
                  TrustHostKey trustHostKey,
                  QWidget *parent = nullptr);
    ServerOpsPane(const quesail::ConnectionProfile &profile,
                  ResolveProfile resolveProfile,
                  TrustHostKey trustHostKey,
                  FocusSection section = FocusSection::Processes,
                  QWidget *parent = nullptr);
    ~ServerOpsPane() override;

    QJsonObject sessionState() const override;
    void setSshProfiles(QVector<quesail::ConnectionProfile> profiles, const QString &preferredId = {});
    void openForSection(FocusSection section);
    FocusSection focusSection() const { return focusedSection_; }
    bool isDedicated() const { return dedicatedMode_; }

private:
    using ExecDone = std::function<void(std::optional<quesail::SshExecResult>, QString)>;

    void initLayout(QVector<quesail::ConnectionProfile> profiles, bool dedicated, FocusSection section);
    void runRemoteCommand(const QString &profileId, const QString &command, ExecDone done);
    void readRemoteFile(const QString &profileId, const QString &path,
                        std::function<void(std::optional<quesail::SftpFileSnapshot>, QString)> done);
    void writeRemoteFile(const QString &profileId, const QString &path, const QByteArray &content,
                         std::function<void(bool, QString)> done);
    void cancelOperations();
    QString selectedServerId() const;
    std::optional<quesail::ConnectionProfile> prepareProfile(const QString &profileId, QString *errorOut);

    QWidget *buildProcessesTab();
    QWidget *buildSystemdTab();
    QWidget *buildNginxTab();
    QWidget *buildFrpTab();
    QWidget *buildDockerTab();
    QWidget *buildDnsTab();
    QWidget *buildFirewallTab();
    QWidget *buildPythonTab();
    QWidget *buildUpdatesTab();
    QWidget *buildFileSearchTab();
    QWidget *buildClusterTab();

    void refreshProcesses();
    void filterProcessesModel();
    void killSelectedProcess(int signal);
    void refreshSystemdUnits();
    void filterSystemdUnitsModel();
    void runSystemdAction(const QString &action);
    void loadSelectedSystemdUnitFile();

    void validateNginxLocal();
    void validateFrpLocal();

    void refreshDockerContainers();
    void runDockerAction(const QString &action);

    void refreshDns();
    void filterDnsModel();
    void refreshFirewall();
    void filterFirewallModel();
    void refreshPython();
    void filterPythonModels();
    void refreshUpdates();
    void filterUpdatesModel();
    void runFileSearch();
    void filterFileSearchResults();
    void runClusterCommand();

    QVector<quesail::ConnectionProfile> sshProfiles_;
    ResolveProfile resolveProfile_;
    TrustHostKey trustHostKey_;
    std::shared_ptr<std::atomic_bool> cancel_;
    FocusSection focusedSection_ = FocusSection::Monitor;
    bool dedicatedMode_ = false;

    QComboBox *serverSelect_ = nullptr;
    QLabel *serverPromptLabel_ = nullptr;
    QToolButton *stopBtn_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    QTabWidget *tabs_ = nullptr;

    // Processes & Systemd
    QLineEdit *procFilterEdit_ = nullptr;
    QTableView *procGrid_ = nullptr;
    QStandardItemModel *procModel_ = nullptr;
    QVector<quesail::ServerProcessInfo> processes_;

    QLineEdit *unitFilterEdit_ = nullptr;
    QTableView *unitGrid_ = nullptr;
    QStandardItemModel *unitModel_ = nullptr;
    QVector<quesail::SystemdUnitInfo> units_;
    QPlainTextEdit *systemdEditor_ = nullptr;
    QLabel *systemdDiagLabel_ = nullptr;

    // Nginx & FRP
    QLineEdit *nginxPathEdit_ = nullptr;
    QPlainTextEdit *nginxEditor_ = nullptr;
    QLabel *nginxDiagLabel_ = nullptr;
    QLineEdit *frpPathEdit_ = nullptr;
    QPlainTextEdit *frpEditor_ = nullptr;
    QLabel *frpDiagLabel_ = nullptr;

    // Docker
    QTableView *dockerGrid_ = nullptr;
    QStandardItemModel *dockerModel_ = nullptr;
    QVector<quesail::DockerContainerInfo> containers_;
    QPlainTextEdit *dockerLogView_ = nullptr;

    // Network / Firewall / DNS / Python / Updates
    QLineEdit *dnsFilterEdit_ = nullptr;
    QTableView *dnsGrid_ = nullptr;
    QStandardItemModel *dnsModel_ = nullptr;
    QVector<quesail::DnsEntryInfo> dnsEntries_;
    QPlainTextEdit *dnsView_ = nullptr;
    QLineEdit *dnsLookupEdit_ = nullptr;

    QLineEdit *firewallFilterEdit_ = nullptr;
    QLabel *firewallStatusLabel_ = nullptr;
    QLabel *firewallPrivilegeLabel_ = nullptr;
    QTableView *firewallGrid_ = nullptr;
    QStandardItemModel *firewallModel_ = nullptr;
    quesail::FirewallInspectResult firewallInspect_;
    QPlainTextEdit *firewallView_ = nullptr;

    QLineEdit *pythonFilterEdit_ = nullptr;
    QTableView *pythonEnvGrid_ = nullptr;
    QStandardItemModel *pythonEnvModel_ = nullptr;
    QTableView *pythonPkgGrid_ = nullptr;
    QStandardItemModel *pythonPkgModel_ = nullptr;
    quesail::PythonInspectResult pythonInspect_;
    QPlainTextEdit *pythonView_ = nullptr;

    QLineEdit *updatesFilterEdit_ = nullptr;
    QLabel *updatesDistroLabel_ = nullptr;
    QLabel *updatesPrivilegeLabel_ = nullptr;
    QTableView *updatesGrid_ = nullptr;
    QStandardItemModel *updatesModel_ = nullptr;
    quesail::SystemUpdatesInspectResult updatesInspect_;
    QPlainTextEdit *updatesView_ = nullptr;

    // File Search
    QLineEdit *searchRootEdit_ = nullptr;
    QLineEdit *searchGlobEdit_ = nullptr;
    QLineEdit *searchTextEdit_ = nullptr;
    QLineEdit *searchResultFilterEdit_ = nullptr;
    QListWidget *searchResultsList_ = nullptr;
    QVector<quesail::ServerFileSearchEntry> searchEntries_;
    QPlainTextEdit *searchPreviewEdit_ = nullptr;

    // Cluster
    QListWidget *clusterHostList_ = nullptr;
    QLineEdit *clusterCommandEdit_ = nullptr;
    QTableView *clusterResultGrid_ = nullptr;
    QStandardItemModel *clusterResultModel_ = nullptr;
    QPlainTextEdit *clusterOutputView_ = nullptr;
};
