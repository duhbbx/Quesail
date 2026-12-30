// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QWidget>
#include <memory>

class QLabel;
class QPlainTextEdit;
class QTabWidget;
class QTableWidget;

namespace quesail::ui {

class PushButton;
class Select;
class TextInput;

class DockerBrowserPane final : public QWidget {
    Q_OBJECT
public:
    explicit DockerBrowserPane(const quesail::ConnectionProfile &profile, QWidget *parent = nullptr);
    ~DockerBrowserPane() override;
    void refreshAll();

signals:
    void createConnectionDraftRequested(const quesail::ConnectionProfile &draft);

protected:
    void changeEvent(QEvent *event) override;

private:
    struct Data;

    QString selectedVolumeName() const;
    void populatePresetSelector();
    void applyFilters();
    void applyThemeVisuals();
    void setStatusMessage(const QString &message);
    void runContainerAction(const QString &action);
    void loadSelectedLogs();
    void inspectSelectedContainer();
    void requestDatabaseDraftForSelectedContainer();
    void deleteSelectedVolume();

    quesail::ConnectionProfile profile_;
    QString activeEndpointRaw_;
    Select *presetSelect_ = nullptr;
    TextInput *filterInput_ = nullptr;
    PushButton *deleteVolumeBtn_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    QTabWidget *tabs_ = nullptr;
    QTableWidget *containersTable_ = nullptr;
    QTableWidget *imagesTable_ = nullptr;
    QTableWidget *volumesTable_ = nullptr;
    QTableWidget *networksTable_ = nullptr;
    QPlainTextEdit *logsEdit_ = nullptr;
    QPlainTextEdit *inspectEdit_ = nullptr;
    std::unique_ptr<Data> data_;
};

} // namespace quesail::ui
