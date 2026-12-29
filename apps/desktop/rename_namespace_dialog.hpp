// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/namespace_rename.hpp"

#include <QDialog>
#include <QJsonObject>
#include <QPointer>
#include <QTimer>
#include <functional>

class QFormLayout;
class QFrame;
class QLabel;
class QProgressBar;
class QSpinBox;
class QStackedWidget;
class QTableWidget;
class QTabWidget;
class SqlReadOnlyView;

namespace quesail::ui {

class RenameNamespaceDialog final : public QDialog {
    Q_OBJECT

public:
    RenameNamespaceDialog(const ConnectionProfile &profile,
                          const CatalogNode &node,
                          QWidget *parent = nullptr);
    ~RenameNamespaceDialog() override;

    NamespaceRenameRequest renameRequest() const;
    NamespaceRenameStrategy selectedStrategy() const;

    void setLivePreflightEnabled(bool enabled) { livePreflightEnabled_ = enabled; }
    void setExecuteHandler(std::function<void(const NamespaceRenameRequest &)> handler);
    void setCancelHandler(std::function<void()> handler);
    void setOpenSqlInEditorHandler(std::function<void(const QString &)> handler);

    void applyTaskProgress(const TaskProgress &progress);
    void applyRenameReport(const NamespaceRenameReport &report);
    void showRestoredReport(const NamespaceRenameReport &report);
    void applyPreflightForTest(const NamespaceRenamePreflight &result) { applyPreflightResult(result); }
    void resetToConfigPage();

protected:
    void changeEvent(QEvent *event) override;

private:
    enum class BannerTone {
        Neutral,
        Success,
        Warning,
        Danger,
    };

    void buildUi();
    void applyThemeColors();
    void applyPreflightBannerStyle();
    void setPreflightDetailText(const QString &text);
    void setFormRowVisible(QWidget *field, bool visible);
    void populateStrategies();
    void updateContextualOptions();
    void updatePreviewSqlLocal();
    void updateActionAvailability();
    void schedulePreflight();
    void runPreflight();
    void applyPreflightResult(const NamespaceRenamePreflight &result);
    void onStartClicked();
    void onExportRollbackClicked();
    void onExportChangePlanClicked();
    void onCopyRollbackClicked();
    void onOpenRollbackInEditorClicked();
    void onBrowseLocalFileClicked();

    ConnectionProfile profile_;
    CatalogNode node_;
    NamespaceKind nsKind_ = NamespaceKind::Database;
    QString oldName_;
    QVector<NamespaceRenameStrategy> strategies_;

    bool livePreflightEnabled_ = true;
    bool preflightRunning_ = false;
    bool executionRunning_ = false;
    bool lastPreflightBlocked_ = false;
    bool applyingTheme_ = false;
    BannerTone bannerTone_ = BannerTone::Neutral;
    quint64 preflightGen_ = 0;
    Cancellation preflightCancel_;
    QTimer preflightDebounce_;
    NamespaceRenamePreflight lastPreflight_;
    NamespaceRenameReport lastReport_;

    std::function<void(const NamespaceRenameRequest &)> executeHandler_;
    std::function<void()> cancelHandler_;
    std::function<void(const QString &)> openSqlInEditorHandler_;

    QStackedWidget *stack_ = nullptr;

    // Page 0: Config & Preflight
    QFormLayout *form_ = nullptr;
    QLabel *titleBadge_ = nullptr;
    QLabel *envBadge_ = nullptr;
    QLabel *oldNameLabel_ = nullptr;
    TextInput *newNameInput_ = nullptr;
    PushButton *browsePathBtn_ = nullptr;
    Select *strategySelect_ = nullptr;
    QLabel *strategyDescLabel_ = nullptr;

    QWidget *oracleUserRow_ = nullptr;
    TextInput *targetPasswordInput_ = nullptr;
    TextInput *targetTablespaceInput_ = nullptr;
    QWidget *lockWaitRow_ = nullptr;
    QSpinBox *lockWaitSpin_ = nullptr;

    QFrame *preflightBanner_ = nullptr;
    QLabel *preflightTitle_ = nullptr;
    QLabel *preflightDetail_ = nullptr;

    CheckBox *chkTerminateSessions_ = nullptr;
    CheckBox *chkRewriteRefs_ = nullptr;
    CheckBox *chkStripDefiner_ = nullptr;
    CheckBox *chkMigrateGrants_ = nullptr;
    CheckBox *chkDropOld_ = nullptr;
    CheckBox *chkUpdateProfile_ = nullptr;

    QFrame *prodConfirmBox_ = nullptr;
    QLabel *prodConfirmHint_ = nullptr;
    TextInput *prodConfirmInput_ = nullptr;

    QTabWidget *previewTabs_ = nullptr;
    SqlReadOnlyView *sqlPreview_ = nullptr;
    SqlReadOnlyView *rewritePreview_ = nullptr;
    SqlReadOnlyView *grantPreview_ = nullptr;

    PushButton *recheckBtn_ = nullptr;
    PushButton *exportPlanBtn_ = nullptr;
    PushButton *startBtn_ = nullptr;
    PushButton *cancelConfigBtn_ = nullptr;

    // Page 1: Execution & Report
    QLabel *execStatusLabel_ = nullptr;
    QProgressBar *execProgress_ = nullptr;
    QFrame *execErrorBanner_ = nullptr;
    QLabel *execErrorTitle_ = nullptr;
    QLabel *execErrorDetail_ = nullptr;
    QTableWidget *reportTable_ = nullptr;
    PushButton *stopBtn_ = nullptr;
    PushButton *copyRollbackBtn_ = nullptr;
    PushButton *openRollbackInEditorBtn_ = nullptr;
    PushButton *exportRollbackBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

bool migrateTableSettingsNamespaceKeys(QJsonObject &tableSettings,
                                       const QString &profileId,
                                       NamespaceKind kind,
                                       const QString &oldName,
                                       const QString &newName);

} // namespace quesail::ui
