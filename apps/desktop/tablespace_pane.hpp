// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/tablespaces.hpp"
#include "workspace_pane.hpp"

#include <QVector>
#include <atomic>
#include <functional>
#include <optional>

class QEvent;
class QFormLayout;
class QLabel;
class QListWidget;
class QPlainTextEdit;
class QTreeWidget;
class QWidget;

namespace quesail::ui {
class CheckBox;
class MultiLineInput;
class NumberInput;
class PushButton;
class Select;
class TextInput;
}

class TablespacePane final : public WorkspacePane {
    Q_OBJECT

public:
    using ProfileResolver = std::function<std::optional<quesail::ConnectionProfile>(const quesail::CatalogNode &)>;
    using MutatedCallback = std::function<void(const quesail::CatalogNode &, quesail::TablespaceAction)>;

    explicit TablespacePane(quesail::ConnectionProfile profile,
                            const quesail::CatalogNode &initialNode,
                            std::optional<quesail::TablespaceAction> initialAction,
                            ProfileResolver profileResolver,
                            MutatedCallback onMutated,
                            QWidget *parent = nullptr);
    ~TablespacePane() override;

    void focusNode(const quesail::CatalogNode &node,
                   std::optional<quesail::TablespaceAction> initialAction = std::nullopt);
    void refresh();
    QJsonObject sessionState() const override;

protected:
    void changeEvent(QEvent *event) override;

private:
    void buildUi();
    void applyThemeStyles();
    void populateSpacesCombo();
    void populateActionList(std::optional<quesail::TablespaceAction> preferredAction);
    void selectAction(quesail::TablespaceAction action);
    void configureFormForAction();
    void setRowVisible(QWidget *fieldWidget, bool visible);
    quesail::TablespaceRequest buildRequest(bool *growthChangedOut = nullptr) const;
    void rebuildPreview();
    void setStatus(const QString &message, bool isError = false, bool isSuccess = false);
    void setWorking(bool working, const QString &message = {});
    void loadSpacesAsync();
    void loadDetailsAsync();
    void executeCurrentAction();
    void populateDetailsViews(const quesail::CatalogObjectDetails &details);
    QString currentFileIdentity() const;

    void updateHeaderTitle();

    quesail::ConnectionProfile profile_;
    quesail::CatalogNode activeNode_;
    quesail::CatalogNode folderNode_;
    ProfileResolver profileResolver_;
    MutatedCallback onMutated_;
    quesail::TablespaceFamily family_ = quesail::TablespaceFamily::Unsupported;
    quesail::TablespaceSurfaceMeta meta_;
    quesail::TablespaceAction activeAction_ = quesail::TablespaceAction::Create;
    QVector<quesail::CatalogNode> spaces_;
    quesail::CatalogObjectDetails details_;
    quesail::Cancellation cancel_;
    std::atomic<bool> working_{false};
    bool createMode_ = false;
    bool sqlValid_ = false;
    bool oldLogging_ = false;
    QString lastGeneratedSql_;

    // Header
    QLabel *iconLabel_ = nullptr;
    QLabel *titleLabel_ = nullptr;
    quesail::ui::Select *spaceSelect_ = nullptr;
    quesail::ui::PushButton *newSpaceBtn_ = nullptr;
    quesail::ui::PushButton *refreshBtn_ = nullptr;

    // Upper overview
    QTreeWidget *propsTree_ = nullptr;
    QTreeWidget *filesTree_ = nullptr;

    // Lower workbench
    QListWidget *actionList_ = nullptr;
    QLabel *actionTitle_ = nullptr;
    QLabel *actionHint_ = nullptr;
    QFormLayout *form_ = nullptr;

    quesail::ui::TextInput *nameInput_ = nullptr;
    quesail::ui::TextInput *ownerInput_ = nullptr;
    quesail::ui::Select *typeSelect_ = nullptr;
    quesail::ui::CheckBox *bigfileCheck_ = nullptr;
    quesail::ui::TextInput *locationInput_ = nullptr;
    quesail::ui::TextInput *logicalFileNameInput_ = nullptr;
    quesail::ui::TextInput *newFilePathInput_ = nullptr;
    quesail::ui::MultiLineInput *segmentLocationsInput_ = nullptr;
    quesail::ui::Select *encryptionSelect_ = nullptr;
    quesail::ui::CheckBox *relativeCheck_ = nullptr;
    quesail::ui::Select *fileSelect_ = nullptr;
    quesail::ui::NumberInput *sizeSpin_ = nullptr;
    quesail::ui::NumberInput *fileLimitSpin_ = nullptr;
    quesail::ui::CheckBox *autoExtendCheck_ = nullptr;
    quesail::ui::NumberInput *growthStepSpin_ = nullptr;
    quesail::ui::CheckBox *growthUnlimitedCheck_ = nullptr;
    quesail::ui::NumberInput *growthLimitSpin_ = nullptr;
    quesail::ui::Select *damengCacheSelect_ = nullptr;
    quesail::ui::CheckBox *loggingCheck_ = nullptr;
    quesail::ui::MultiLineInput *commentInput_ = nullptr;
    quesail::ui::TextInput *maxSizeInput_ = nullptr;
    quesail::ui::Select *db2ResizeSelect_ = nullptr;
    quesail::ui::TextInput *db2IncreaseInput_ = nullptr;
    quesail::ui::Select *plannerOptionSelect_ = nullptr;
    quesail::ui::TextInput *plannerValueInput_ = nullptr;
    quesail::ui::MultiLineInput *replicaInput_ = nullptr;
    quesail::ui::MultiLineInput *readReplicaInput_ = nullptr;
    quesail::ui::TextInput *confirmInput_ = nullptr;

    QPlainTextEdit *sqlPreview_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    quesail::ui::PushButton *copySqlBtn_ = nullptr;
    quesail::ui::PushButton *stopBtn_ = nullptr;
    quesail::ui::PushButton *executeBtn_ = nullptr;
};
