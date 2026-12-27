// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/k8s_ldap_tools.hpp"

#include <QPointer>
#include <QProcessEnvironment>
#include <QStringList>
#include <QVector>

class QAbstractTableModel;
class QLabel;
class QProcess;
class QTableWidget;

namespace quesail::ui {
class Button;
class CheckBox;
class MultiLineInput;
class NumberInput;
class ObjectGrid;
class Select;
class TextInput;
} // namespace quesail::ui

struct K8sOpTarget {
    QString kubeconfigPath;
    QString context;
    QString ns;
    QString kind;
    QString name;
    QStringList containers;
    QString serverUrl;
    bool insecureSkipTlsVerify = false;
    QString bearerToken;
};

QStringList applyK8sConnectionFlags(QStringList args, const K8sOpTarget &target);
QProcessEnvironment buildK8sProcessEnvironment(const K8sOpTarget &target);
QString redactK8sToken(QString text, const K8sOpTarget &target);

class K8sLogsDialog final : public quesail::ui::Dialog {
    Q_OBJECT
public:
    explicit K8sLogsDialog(const K8sOpTarget &target, QWidget *parent = nullptr);
    ~K8sLogsDialog() override;

private:
    void startStreaming();
    void stopStreaming();
    void rebuildFilteredView();
    void appendLogLine(const QString &line);
    void copyLogs();

    K8sOpTarget target_;
    quesail::ui::Select *containerSelect_ = nullptr;
    quesail::ui::NumberInput *tailSpin_ = nullptr;
    quesail::ui::CheckBox *timestampCheck_ = nullptr;
    quesail::ui::CheckBox *autoScrollCheck_ = nullptr;
    quesail::ui::TextInput *filterInput_ = nullptr;
    quesail::ui::Button *startBtn_ = nullptr;
    quesail::ui::Button *stopBtn_ = nullptr;
    quesail::ui::Button *clearBtn_ = nullptr;
    quesail::ui::Button *copyBtn_ = nullptr;
    quesail::ui::MultiLineInput *logView_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    QPointer<QProcess> process_;
    QStringList bufferedLines_;
    QString pendingPartial_;
};

class K8sYamlDialog final : public quesail::ui::Dialog {
    Q_OBJECT
public:
    explicit K8sYamlDialog(const K8sOpTarget &target, QWidget *parent = nullptr);
    ~K8sYamlDialog() override;

    void loadYaml();

private:
    void runCommand(const QStringList &args, const QByteArray &stdinBytes,
                    const QString &label, bool refreshAfterSuccess);
    void stopCommand();
    void applyYaml();
    void scaleResource();
    void rolloutRestart();
    void deleteResource();
    void updateDiffHint();
    void setBusy(bool busy);

    K8sOpTarget target_;
    QString originalYaml_;
    quesail::ui::MultiLineInput *editor_ = nullptr;
    QLabel *diffHintLabel_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    quesail::ui::NumberInput *replicasSpin_ = nullptr;
    quesail::ui::Button *reloadBtn_ = nullptr;
    quesail::ui::Button *applyBtn_ = nullptr;
    quesail::ui::Button *scaleBtn_ = nullptr;
    quesail::ui::Button *restartBtn_ = nullptr;
    quesail::ui::Button *deleteBtn_ = nullptr;
    quesail::ui::Button *stopBtn_ = nullptr;
    QPointer<QProcess> process_;
    bool busy_ = false;
};

class K8sEventsDialog final : public quesail::ui::Dialog {
    Q_OBJECT
public:
    explicit K8sEventsDialog(const K8sOpTarget &target, QWidget *parent = nullptr);
    ~K8sEventsDialog() override;

    void refreshEvents();

private:
    class EventsModel;
    void stopProcess();
    void copyEvents();

    K8sOpTarget target_;
    quesail::ui::TextInput *fieldFilterInput_ = nullptr;
    quesail::ui::Button *refreshBtn_ = nullptr;
    quesail::ui::Button *stopBtn_ = nullptr;
    quesail::ui::Button *copyBtn_ = nullptr;
    quesail::ui::ObjectGrid *table_ = nullptr;
    EventsModel *model_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    QPointer<QProcess> process_;
};

class K8sPortForwardDialog final : public quesail::ui::Dialog {
    Q_OBJECT
public:
    explicit K8sPortForwardDialog(const K8sOpTarget &target, QWidget *parent = nullptr);
    ~K8sPortForwardDialog() override;

private:
    struct ForwardRow {
        QString label;
        QString displayCmd;
        QString status;
        QPointer<QProcess> process;
    };

    void startForward();
    void stopSelected();
    void removeSelected();
    void stopAll();
    void refreshTable();

    K8sOpTarget target_;
    quesail::ui::Select *resourceTypeSelect_ = nullptr;
    quesail::ui::TextInput *resourceNameInput_ = nullptr;
    quesail::ui::TextInput *listenAddressInput_ = nullptr;
    quesail::ui::NumberInput *localPortSpin_ = nullptr;
    quesail::ui::NumberInput *remotePortSpin_ = nullptr;
    quesail::ui::Button *startBtn_ = nullptr;
    quesail::ui::Button *stopBtn_ = nullptr;
    quesail::ui::Button *removeBtn_ = nullptr;
    QTableWidget *table_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    QVector<ForwardRow> rows_;
};

class K8sExecDialog final : public quesail::ui::Dialog {
    Q_OBJECT
public:
    explicit K8sExecDialog(const K8sOpTarget &target, QWidget *parent = nullptr);
    ~K8sExecDialog() override;

private:
    void executeCommand();
    void stopCommand();
    void copyOutput();

    K8sOpTarget target_;
    quesail::ui::Select *containerSelect_ = nullptr;
    quesail::ui::TextInput *commandInput_ = nullptr;
    quesail::ui::Button *runBtn_ = nullptr;
    quesail::ui::Button *stopBtn_ = nullptr;
    quesail::ui::Button *clearBtn_ = nullptr;
    quesail::ui::Button *copyBtn_ = nullptr;
    quesail::ui::MultiLineInput *outputView_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    QPointer<QProcess> process_;
};
