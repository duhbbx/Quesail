#pragma once

#include "quesail/k8s_ldap_tools.hpp"
#include "quesail/types.hpp"
#include "workspace_pane.hpp"

#include <QPointer>
#include <QProcessEnvironment>
#include <QStringList>
#include <QVector>

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

class QLabel;
class QProcess;
class QTabWidget;

namespace quesail::ui {
class Button;
class CheckBox;
class MultiLineInput;
class ObjectGrid;
class ObjectTree;
class Select;
class TextInput;
} // namespace quesail::ui

/// Workspace pane providing Kubernetes resource browsing and LDAP directory inspection.
class InfraBrowserPane final : public WorkspacePane {
    Q_OBJECT

public:
    explicit InfraBrowserPane(QWidget *parent = nullptr);
    explicit InfraBrowserPane(const quesail::ConnectionProfile &profile,
                              const QString &scope = {},
                              const QString &resourceKind = {},
                              QWidget *parent = nullptr);
    ~InfraBrowserPane() override;

    QJsonObject sessionState() const override;
    void restoreSessionState(const QJsonObject &state);

private:
    class KubeResourceTableModel;
    class LdapAttributeTableModel;

    struct CommandOutput {
        bool started = false;
        bool cancelled = false;
        bool timedOut = false;
        bool outputTruncated = false;
        int exitCode = -1;
        QByteArray stdoutBytes;
        QString stderrText;
        QString errorText;
    };

    struct ProcessHandle {
        std::shared_ptr<std::atomic_bool> cancel;
        QPointer<QProcess> process;
    };

    QWidget *buildKubeTab();
    QWidget *buildLdapTab();

    void browseKubeconfigFile();
    void loadKubeContexts();
    void queryKubeResources();
    void viewSelectedPodLogs();
    void openK8sLogsDialog();
    void openK8sYamlDialog();
    void openK8sEventsDialog();
    void openK8sPortForwardDialog();
    void openK8sExecDialog();
    void stopKubeOperation();
    void onKubeResourceSelected(int row);
    void copyKubeDetail();
    void updateKubeActionStates();

    void executeLdapSearch();
    void stopLdapOperation();
    void populateLdapTree();
    void onLdapTreeSelectionChanged();
    void copyLdapEntryDetails();
    void openLdapEditDialog(bool createNew);
    void updateLdapActionStates();

    void launchProcessTask(const QString &program,
                           const QStringList &args,
                           const QProcessEnvironment &env,
                           std::shared_ptr<std::atomic_bool> cancel,
                           std::function<void(CommandOutput)> onFinished);
    void cancelTrackedProcesses(const std::shared_ptr<std::atomic_bool> &cancel);
    void stopAllProcesses();

    QString resolvedKubeconfigPath() const;
    QProcessEnvironment kubeProcessEnvironment() const;

    QTabWidget *tabs_ = nullptr;
    QLabel *titleLabel_ = nullptr;
    std::optional<quesail::ConnectionProfile> boundProfile_;

    // Kubernetes tab controls
    quesail::ui::TextInput *kubeconfigInput_ = nullptr;
    quesail::ui::Button *kubeBrowseBtn_ = nullptr;
    quesail::ui::Button *kubeLoadCtxBtn_ = nullptr;
    quesail::ui::Select *kubeContextSelect_ = nullptr;
    quesail::ui::TextInput *kubeNamespaceInput_ = nullptr;
    quesail::ui::Select *kubeKindSelect_ = nullptr;
    quesail::ui::Button *kubeQueryBtn_ = nullptr;
    quesail::ui::Button *kubeLogsBtn_ = nullptr;
    quesail::ui::Button *kubeStreamLogsBtn_ = nullptr;
    quesail::ui::Button *kubeYamlBtn_ = nullptr;
    quesail::ui::Button *kubeEventsBtn_ = nullptr;
    quesail::ui::Button *kubePortForwardBtn_ = nullptr;
    quesail::ui::Button *kubeExecBtn_ = nullptr;
    quesail::ui::Button *kubeStopBtn_ = nullptr;
    QLabel *kubeStatusLabel_ = nullptr;
    quesail::ui::ObjectGrid *kubeTable_ = nullptr;
    KubeResourceTableModel *kubeModel_ = nullptr;
    QLabel *kubeDetailTitle_ = nullptr;
    QLabel *kubeMaskBadge_ = nullptr;
    quesail::ui::Button *kubeCopyDetailBtn_ = nullptr;
    quesail::ui::MultiLineInput *kubeDetailView_ = nullptr;

    QVector<quesail::KubeContextInfo> kubeContexts_;
    QVector<quesail::KubeResourceItem> kubeResources_;
    bool kubeBusy_ = false;
    quint64 kubeGeneration_ = 0;
    std::shared_ptr<std::atomic_bool> kubeCancel_;

    // LDAP tab controls
    quesail::ui::TextInput *ldapUrlInput_ = nullptr;
    quesail::ui::TextInput *ldapBaseDnInput_ = nullptr;
    quesail::ui::TextInput *ldapBindDnInput_ = nullptr;
    quesail::ui::TextInput *ldapFilterInput_ = nullptr;
    quesail::ui::CheckBox *ldapStartTlsCheck_ = nullptr;
    quesail::ui::CheckBox *ldapMaskSecretsCheck_ = nullptr;
    quesail::ui::Button *ldapSearchBtn_ = nullptr;
    quesail::ui::Button *ldapStopBtn_ = nullptr;
    QLabel *ldapStatusLabel_ = nullptr;
    quesail::ui::ObjectTree *ldapTree_ = nullptr;
    quesail::ui::ObjectGrid *ldapAttrTable_ = nullptr;
    LdapAttributeTableModel *ldapAttrModel_ = nullptr;
    QLabel *ldapEntryTitle_ = nullptr;
    QLabel *ldapMaskBadge_ = nullptr;
    quesail::ui::Button *ldapCopyBtn_ = nullptr;
    quesail::ui::Button *ldapNewBtn_ = nullptr;
    quesail::ui::Button *ldapEditBtn_ = nullptr;

    QVector<quesail::LdapEntry> ldapEntries_;
    bool ldapBusy_ = false;
    quint64 ldapGeneration_ = 0;
    std::shared_ptr<std::atomic_bool> ldapCancel_;

    std::vector<ProcessHandle> activeProcesses_;
};
