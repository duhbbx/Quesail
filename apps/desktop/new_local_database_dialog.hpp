// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/local_database_create.hpp"

#include <QVector>

class QLabel;
class QListWidget;
class QProgressBar;
class QStackedWidget;

namespace quesail::ui {
class FirebirdEmbeddedInstaller;
class SqlCipherInstaller;
}

class NewLocalDatabaseDialog final : public quesail::ui::Dialog {
    Q_OBJECT

public:
    enum { ManageDrivers = 2 };

    explicit NewLocalDatabaseDialog(const QVector<quesail::ConnectionGroup>& groups,
                                    const QString& defaultGroupId,
                                    QWidget* parent = nullptr);

    quesail::DatabaseKind selectedDriver() const { return selectedDriver_; }
    quesail::ConnectionProfile createdProfile() const { return createdProfile_; }
    QStringList importedTables() const { return importedTables_; }
    void resumeAfterDriverManagement(const QString& jar);

    void reject() override;

protected:
    void changeEvent(QEvent* event) override;

private:
    void buildUi(const QVector<quesail::ConnectionGroup>& groups, const QString& defaultGroupId);
    void applyTheme();
    void selectEngine(quesail::DatabaseKind kind, bool sqlCipher = false);
    void updatePathPreview();
    void refreshDriverStatus();
    quesail::LocalDatabaseCreateOptions buildOptions() const;
    void setBusy(bool busy);
    void setFeedback(const QString& text, const QString& color = {});
    void startFirebirdEmbeddedDownload();
    void startSqlCipherDownload();
    void handleCreateClicked();

    quesail::DatabaseKind selectedDriver_ = quesail::DatabaseKind::SQLite;
    bool selectedSqlCipher_ = false;
    QString customJdbcJar_;
    quesail::ConnectionProfile createdProfile_;
    QStringList importedTables_;
    quesail::Cancellation cancel_;
    bool busy_ = false;
    bool applyingTheme_ = false;
    QString appliedThemeKey_;

    QVector<quesail::ui::PushButton*> engineButtons_;
    QLabel* driverStatusLabel_ = nullptr;
    quesail::ui::PushButton* openDriversBtn_ = nullptr;
    quesail::ui::PushButton* downloadFirebirdBtn_ = nullptr;
    quesail::ui::PushButton* cancelFirebirdDownloadBtn_ = nullptr;
    QProgressBar* firebirdDownloadProgress_ = nullptr;
    quesail::ui::FirebirdEmbeddedInstaller* firebirdInstaller_ = nullptr;
    quesail::ui::PushButton* downloadSqlCipherBtn_ = nullptr;
    quesail::ui::PushButton* cancelSqlCipherDownloadBtn_ = nullptr;
    quesail::ui::SqlCipherInstaller* sqlCipherInstaller_ = nullptr;

    quesail::ui::TextInput* dbNameInput_ = nullptr;
    quesail::ui::TextInput* dirInput_ = nullptr;
    quesail::ui::PushButton* dirBrowseBtn_ = nullptr;
    quesail::ui::TextInput* connNameInput_ = nullptr;
    quesail::ui::Select* groupSelect_ = nullptr;
    QLabel* pathPreview_ = nullptr;

    QStackedWidget* optionsStack_ = nullptr;
    quesail::ui::Select* sqliteJournal_ = nullptr;
    quesail::ui::Select* sqlitePageSize_ = nullptr;
    quesail::ui::CheckBox* sqliteForeignKeys_ = nullptr;

    quesail::ui::TextInput* sqlCipherPassword_ = nullptr;
    quesail::ui::TextInput* sqlCipherConfirmPassword_ = nullptr;
    quesail::ui::Select* sqlCipherCompat_ = nullptr;
    quesail::ui::Select* sqlCipherJournal_ = nullptr;
    quesail::ui::Select* sqlCipherPageSize_ = nullptr;
    quesail::ui::NumberInput* sqlCipherKdfIter_ = nullptr;
    quesail::ui::TextInput* sqlCipherLibPath_ = nullptr;
    quesail::ui::PushButton* sqlCipherLibBrowseBtn_ = nullptr;
    quesail::ui::CheckBox* sqlCipherForeignKeys_ = nullptr;

    QListWidget* duckImportList_ = nullptr;
    quesail::ui::PushButton* duckAddBtn_ = nullptr;
    quesail::ui::PushButton* duckRemoveBtn_ = nullptr;
    quesail::ui::PushButton* duckClearBtn_ = nullptr;

    quesail::ui::Select* h2CompatMode_ = nullptr;
    quesail::ui::TextInput* h2User_ = nullptr;
    quesail::ui::TextInput* h2Password_ = nullptr;

    quesail::ui::Select* h2LegacyCompatMode_ = nullptr;
    quesail::ui::TextInput* h2LegacyUser_ = nullptr;
    quesail::ui::TextInput* h2LegacyPassword_ = nullptr;

    quesail::ui::TextInput* hsqlUser_ = nullptr;
    quesail::ui::TextInput* hsqlPassword_ = nullptr;

    quesail::ui::TextInput* derbyUser_ = nullptr;
    quesail::ui::TextInput* derbyPassword_ = nullptr;

    quesail::ui::Select* firebirdCharset_ = nullptr;
    quesail::ui::Select* firebirdPageSize_ = nullptr;
    quesail::ui::TextInput* firebirdRuntimeDir_ = nullptr;
    quesail::ui::PushButton* firebirdRuntimeBrowseBtn_ = nullptr;

    quesail::ui::Select* accessFormat_ = nullptr;

    QLabel* resultLabel_ = nullptr;
    quesail::ui::PushButton* preflightBtn_ = nullptr;
    quesail::ui::PushButton* cancelBtn_ = nullptr;
    quesail::ui::PushButton* createBtn_ = nullptr;
};
