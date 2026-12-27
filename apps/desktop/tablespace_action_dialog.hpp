// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/tablespaces.hpp"

#include <QStringList>
#include <QVariantList>
#include <atomic>
#include <functional>
#include <optional>

class QEvent;
class QFormLayout;
class QFrame;
class QLabel;
class QPlainTextEdit;
class QScrollArea;
class QWidget;

namespace quesail::ui {

class TablespaceActionDialog final : public Dialog {
    Q_OBJECT

public:
    using ProfileResolver = std::function<std::optional<quesail::ConnectionProfile>(const quesail::CatalogNode &)>;

    explicit TablespaceActionDialog(quesail::ConnectionProfile profile,
                                    const quesail::CatalogNode &targetNode,
                                    quesail::TablespaceAction action,
                                    const QStringList &existingNames = {},
                                    const QVariantList &dataFiles = {},
                                    const QString &initialFileIdentity = {},
                                    ProfileResolver profileResolver = {},
                                    QWidget *parent = nullptr);
    ~TablespaceActionDialog() override;

    quesail::TablespaceAction action() const { return action_; }
    quesail::TablespaceRequest buildRequest(bool *growthChangedOut = nullptr) const;
    QString generatedSql() const { return lastGeneratedSql_; }
    bool isNameDuplicate() const;
    QString suggestedPath() const;
    bool isAdvancedExpanded() const { return advancedExpanded_; }
    void setAdvancedExpanded(bool expanded);
    void showInlineError(const QString &message);
    void clearInlineError();

signals:
    void applied(const QString &tablespaceName, quesail::TablespaceAction action);

protected:
    void changeEvent(QEvent *event) override;
    void reject() override;

private:
    void buildUi();
    void configureFieldsForAction();
    void setRowVisible(QWidget *fieldWidget, bool visible);
    void populateDataFiles(const QString &initialFileIdentity);
    void syncControlsFromSelectedFile();
    void applyTheme();
    void refreshValidationAndSql();
    void submitAction();
    void setWorking(bool working, const QString &message = {});
    void syncFormHeight(bool allowShrink = false);
    bool supportsCreateSizing() const;
    bool supportsCreatePath() const;
    bool hasCreateGrowth() const;
    bool hasAdvancedOptions() const;
    int effectiveSizeMiB() const;
    QString currentFileIdentity() const;

    quesail::ConnectionProfile profile_;
    quesail::CatalogNode targetNode_;
    quesail::TablespaceAction action_ = quesail::TablespaceAction::Create;
    quesail::TablespaceFamily family_ = quesail::TablespaceFamily::Unsupported;
    quesail::TablespaceSurfaceMeta meta_;
    QStringList existingNames_;
    QVariantList dataFiles_;
    ProfileResolver profileResolver_;
    quesail::Cancellation cancel_;
    std::atomic<bool> working_{false};
    bool advancedExpanded_ = false;
    bool userInteracted_ = false;
    bool sqlValid_ = false;
    bool oldLogging_ = false;
    bool applyingTheme_ = false;
    QString lastGeneratedSql_;

    // Header
    QLabel *titleLabel_ = nullptr;
    QLabel *targetBadge_ = nullptr;
    QLabel *hintLabel_ = nullptr;
    QScrollArea *formScroll_ = nullptr;
    QWidget *formBody_ = nullptr;
    int heightBeforeError_ = 0;

    // Main adaptive form
    QFormLayout *form_ = nullptr;
    TextInput *nameInput_ = nullptr;
    QLabel *nameFeedback_ = nullptr;
    QWidget *nameBox_ = nullptr;
    Select *typeSelect_ = nullptr;
    TextInput *ownerInput_ = nullptr;
    Select *encryptionSelect_ = nullptr;
    Select *damengCacheSelect_ = nullptr;
    Select *fileSelect_ = nullptr;
    TextInput *logicalFileNameInput_ = nullptr;
    QWidget *pathBox_ = nullptr;
    TextInput *locationInput_ = nullptr;
    PushButton *suggestPathBtn_ = nullptr;
    TextInput *newFilePathInput_ = nullptr;
    QWidget *sizeBox_ = nullptr;
    NumberInput *sizeSpin_ = nullptr;
    Select *sizeUnitSelect_ = nullptr;
    NumberInput *fileLimitSpin_ = nullptr;
    CheckBox *autoExtendCheck_ = nullptr;
    NumberInput *growthStepSpin_ = nullptr;
    CheckBox *growthUnlimitedCheck_ = nullptr;
    NumberInput *growthLimitSpin_ = nullptr;
    CheckBox *loggingCheck_ = nullptr;
    MultiLineInput *commentInput_ = nullptr;
    TextInput *maxSizeInput_ = nullptr;
    Select *db2ResizeSelect_ = nullptr;
    TextInput *db2IncreaseInput_ = nullptr;
    Select *plannerOptionSelect_ = nullptr;
    TextInput *plannerValueInput_ = nullptr;
    MultiLineInput *replicaInput_ = nullptr;
    MultiLineInput *readReplicaInput_ = nullptr;
    TextInput *confirmInput_ = nullptr;

    // Collapsible advanced section (Create only)
    PushButton *advancedToggleBtn_ = nullptr;
    QFrame *advancedPanel_ = nullptr;
    QFormLayout *advancedForm_ = nullptr;
    CheckBox *bigfileCheck_ = nullptr;
    CheckBox *relativeCheck_ = nullptr;
    TextInput *advMaxSizeInput_ = nullptr;
    MultiLineInput *segmentLocationsInput_ = nullptr;
    MultiLineInput *advReplicaInput_ = nullptr;
    MultiLineInput *advReadReplicaInput_ = nullptr;

    // SQL preview & alerts
    QPlainTextEdit *sqlPreview_ = nullptr;
    PushButton *copySqlBtn_ = nullptr;
    QFrame *errorBanner_ = nullptr;
    QLabel *errorBannerLabel_ = nullptr;

    // Footer
    QLabel *statusLabel_ = nullptr;
    PushButton *stopBtn_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *executeBtn_ = nullptr;
};

} // namespace quesail::ui
