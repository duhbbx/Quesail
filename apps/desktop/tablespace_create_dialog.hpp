// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/tablespaces.hpp"

#include <QStringList>
#include <atomic>
#include <functional>
#include <optional>

class QEvent;
class QFrame;
class QLabel;
class QPlainTextEdit;
class QStackedWidget;
class QWidget;

namespace quesail::ui {

class TablespaceCreateDialog final : public Dialog {
    Q_OBJECT

public:
    using ProfileResolver = std::function<std::optional<quesail::ConnectionProfile>(const quesail::CatalogNode &)>;

    explicit TablespaceCreateDialog(quesail::ConnectionProfile profile,
                                    const quesail::CatalogNode &folderNode,
                                    const QStringList &existingNames,
                                    ProfileResolver profileResolver = {},
                                    QWidget *parent = nullptr);
    ~TablespaceCreateDialog() override;

    int currentStep() const { return currentStep_; }
    void goToStep(int step);
    quesail::TablespaceRequest buildRequest() const;
    QString generatedSql() const { return lastGeneratedSql_; }
    bool isNameDuplicate() const;
    QString suggestedPath() const;

signals:
    void created(const QString &tablespaceName);

protected:
    void changeEvent(QEvent *event) override;

private:
    void buildUi();
    QWidget *buildStep1Basic(QWidget *parent);
    QWidget *buildStep2Storage(QWidget *parent);
    QWidget *buildStep3Files(QWidget *parent);
    QWidget *buildStep4Confirm(QWidget *parent);
    void applyTheme();
    void updateStepper();
    void updateNavigation();
    void refreshValidation();
    void refreshSummaryAndSql();
    void submitCreate();
    void setWorking(bool working, const QString &message = {});
    void showInlineError(const QString &message);
    void clearInlineError();
    bool supportsCreateSizing() const;
    bool supportsCreatePath() const;
    bool hasAdvancedOptions() const;
    bool hasCreateGrowth() const;
    int effectiveSizeMiB() const;

    quesail::ConnectionProfile profile_;
    quesail::CatalogNode folderNode_;
    quesail::TablespaceFamily family_ = quesail::TablespaceFamily::Unsupported;
    quesail::TablespaceSurfaceMeta meta_;
    QStringList existingNames_;
    ProfileResolver profileResolver_;
    quesail::Cancellation cancel_;
    std::atomic<bool> working_{false};
    int currentStep_ = 0;
    QString lastGeneratedSql_;
    bool sqlValid_ = false;
    bool advancedExpanded_ = false;
    bool applyingTheme_ = false;

    // Stepper
    QLabel *stepBadges_[4] = {nullptr, nullptr, nullptr, nullptr};
    QLabel *stepConnectors_[3] = {nullptr, nullptr, nullptr};
    QStackedWidget *pages_ = nullptr;

    // Step 1: Basic
    TextInput *nameInput_ = nullptr;
    QLabel *nameFeedback_ = nullptr;
    Select *typeSelect_ = nullptr;
    QWidget *typeRow_ = nullptr;
    TextInput *ownerInput_ = nullptr;
    QWidget *ownerRow_ = nullptr;
    Select *encryptionSelect_ = nullptr;
    QWidget *encryptionRow_ = nullptr;
    Select *damengCacheSelect_ = nullptr;
    QWidget *damengCacheRow_ = nullptr;
    QLabel *basicHintLabel_ = nullptr;

    // Step 2: Storage
    QFrame *autoStorageInfoCard_ = nullptr;
    QWidget *sizingGroup_ = nullptr;
    NumberInput *sizeSpin_ = nullptr;
    Select *sizeUnitSelect_ = nullptr;
    QWidget *growthGroup_ = nullptr;
    CheckBox *autoExtendCheck_ = nullptr;
    NumberInput *growthStepSpin_ = nullptr;
    CheckBox *growthUnlimitedCheck_ = nullptr;
    NumberInput *growthLimitSpin_ = nullptr;
    QLabel *autoExtendOffHint_ = nullptr;
    PushButton *advancedToggleBtn_ = nullptr;
    QFrame *advancedPanel_ = nullptr;
    CheckBox *bigfileCheck_ = nullptr;
    QWidget *bigfileRow_ = nullptr;
    CheckBox *relativeCheck_ = nullptr;
    QWidget *relativeRow_ = nullptr;
    TextInput *maxSizeInput_ = nullptr;
    QWidget *maxSizeRow_ = nullptr;
    MultiLineInput *segmentLocationsInput_ = nullptr;
    QWidget *segmentLocationsRow_ = nullptr;
    MultiLineInput *replicaInput_ = nullptr;
    QWidget *replicaRow_ = nullptr;
    MultiLineInput *readReplicaInput_ = nullptr;
    QWidget *readReplicaRow_ = nullptr;

    // Step 3: Data files
    QFrame *autoFilesInfoCard_ = nullptr;
    QWidget *filePathGroup_ = nullptr;
    TextInput *locationInput_ = nullptr;
    PushButton *suggestPathBtn_ = nullptr;
    QLabel *pathHintLabel_ = nullptr;
    QFrame *fileSummaryCard_ = nullptr;
    QLabel *fileSummaryLabel_ = nullptr;

    // Step 4: Confirm
    QLabel *summaryBasicLabel_ = nullptr;
    QLabel *summaryStorageLabel_ = nullptr;
    QLabel *summaryFilesLabel_ = nullptr;
    QPlainTextEdit *sqlPreview_ = nullptr;
    PushButton *copySqlBtn_ = nullptr;
    QFrame *summaryCard_ = nullptr;

    // Alerts & Footer
    QFrame *errorBanner_ = nullptr;
    QLabel *errorBannerLabel_ = nullptr;
    QLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *prevBtn_ = nullptr;
    PushButton *nextBtn_ = nullptr;
    PushButton *createBtn_ = nullptr;
};

} // namespace quesail::ui
