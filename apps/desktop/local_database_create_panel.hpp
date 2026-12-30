// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/local_database_create.hpp"

#include <QWidget>
#include <functional>

class QLabel;
class QVBoxLayout;

class LocalDatabaseCreatePanel final : public QWidget {
    Q_OBJECT

public:
    explicit LocalDatabaseCreatePanel(QWidget* parent = nullptr);

    bool updateForDriver(quesail::DatabaseKind kind, bool h2FileMode, bool editing, bool remoteOrHttp);
    bool isCreateMode() const;
    void resetToOpenMode();

    QString browseFile(QWidget* parent, quesail::DatabaseKind kind, bool h2FileMode,
                       const QString& currentPath) const;
    void updatePathPreview(const QString& rawPath) const;
    quesail::LocalDatabaseCreateOptions buildOptions(const quesail::ConnectionProfile& profile) const;
    void applyCreatedProfileDefaults(quesail::ConnectionProfile& profile) const;
    void syncHostControls(quesail::ui::PushButton* browseBtn, quesail::ui::PushButton* saveBtn,
                          quesail::ui::TextInput* pathEdit, quesail::ui::CheckBox* readOnlyCheck,
                          quesail::DatabaseKind kind, bool h2FileMode, bool remoteOrHttp) const;
    void showPreflightFeedback(const quesail::ConnectionProfile& profile,
                               const std::function<void(const QString&, const QString&)>& setResult) const;
    void beginCreateSave(QWidget* host,
                         const quesail::ConnectionProfile& profile,
                         const quesail::Cancellation& cancel,
                         const std::function<void(bool)>& setBusy,
                         const std::function<void(const QString&, const QString&)>& setResult,
                         const std::function<void(const QString&)>& onCreated) const;

    static void runCreateAsync(QWidget* host,
                               const quesail::LocalDatabaseCreateOptions& options,
                               const quesail::Cancellation& cancel,
                               std::function<void(const quesail::LocalDatabaseCreateResult&)> onDone);

signals:
    void modeChanged(bool createMode);

private:
    void refreshModeVisibility();
    void refreshThemeStyles();

    quesail::DatabaseKind kind_ = quesail::DatabaseKind::Unknown;
    bool h2FileMode_ = false;
    bool allowed_ = false;
    bool optionsExpanded_ = false;

    quesail::ui::RadioButton* openExisting_ = nullptr;
    quesail::ui::RadioButton* createNew_ = nullptr;
    QWidget* createDetails_ = nullptr;
    QLabel* pathPreview_ = nullptr;
    quesail::ui::PushButton* optionsToggle_ = nullptr;
    QWidget* optionsBody_ = nullptr;

    QWidget* sqliteOptionsRow_ = nullptr;
    quesail::ui::Select* sqliteJournal_ = nullptr;
    quesail::ui::Select* sqlitePageSize_ = nullptr;
    quesail::ui::CheckBox* sqliteForeignKeys_ = nullptr;

    QWidget* h2OptionsRow_ = nullptr;
    quesail::ui::Select* h2CompatMode_ = nullptr;

    QWidget* firebirdOptionsRow_ = nullptr;
    quesail::ui::Select* firebirdCharset_ = nullptr;
    quesail::ui::Select* firebirdPageSize_ = nullptr;

    QWidget* accessOptionsRow_ = nullptr;
    quesail::ui::Select* accessFormatVersion_ = nullptr;

    QLabel* duckDbHint_ = nullptr;
    QString lastRawPath_;
};
