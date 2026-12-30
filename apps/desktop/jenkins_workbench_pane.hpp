// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/jenkins_client.hpp"
#include "quesail/types.hpp"

#include <QVector>
#include <QWidget>

class QEvent;
class QLabel;
class QPlainTextEdit;
class QTableWidget;

namespace quesail::ui {

class PushButton;
class SingleLineStatusLabel;
class TextInput;

class JenkinsWorkbenchPane final : public QWidget {
    Q_OBJECT
public:
    explicit JenkinsWorkbenchPane(const quesail::ConnectionProfile &profile,
                                  QWidget *parent = nullptr);
    ~JenkinsWorkbenchPane() override;

    void refreshAll();

    const quesail::ConnectionProfile &profile() const { return profile_; }
    QLabel *engineBadge() const { return engineBadge_; }
    TextInput *filterInput() const { return filterInput_; }
    PushButton *refreshButton() const { return refreshBtn_; }
    PushButton *triggerButton() const { return triggerBtn_; }
    PushButton *copyLogButton() const { return copyLogBtn_; }
    SingleLineStatusLabel *statusLabel() const { return statusLabel_; }
    QTableWidget *jobsTable() const { return jobsTable_; }
    QTableWidget *buildsTable() const { return buildsTable_; }
    QPlainTextEdit *consoleEdit() const { return consoleEdit_; }

protected:
    void changeEvent(QEvent *event) override;

private:
    void setupUi();
    void applyThemeVisuals();
    void recolorTableStates();
    void applyFilter(const QString &preferredJobFullName = {});
    void populateBuildsTable();
    void loadBuildsForSelectedJob();
    void loadConsoleForSelectedBuild();
    void onTriggerBuildClicked();
    void onCopyLogClicked();
    void updateActionButtons();
    void updateConsoleHeader();
    void setStatus(const QString &message, const QString &tone = {});
    const quesail::JenkinsJob *selectedJob() const;
    const quesail::JenkinsBuild *selectedBuild() const;

    quesail::ConnectionProfile profile_;
    quesail::JenkinsServerInfo serverInfo_;
    QVector<quesail::JenkinsJob> visibleJobs_;
    QVector<quesail::JenkinsBuild> builds_;

    QString activeBuildsJob_;
    qint64 activeConsoleBuild_ = 0;
    bool consoleTruncated_ = false;

    quint64 infoGen_ = 0;
    quint64 buildsGen_ = 0;
    quint64 consoleGen_ = 0;
    bool mutating_ = false;

    QLabel *engineBadge_ = nullptr;
    TextInput *filterInput_ = nullptr;
    PushButton *refreshBtn_ = nullptr;
    PushButton *triggerBtn_ = nullptr;
    PushButton *copyLogBtn_ = nullptr;
    SingleLineStatusLabel *statusLabel_ = nullptr;

    QTableWidget *jobsTable_ = nullptr;
    QTableWidget *buildsTable_ = nullptr;
    QLabel *consoleHeader_ = nullptr;
    QPlainTextEdit *consoleEdit_ = nullptr;
};

} // namespace quesail::ui
