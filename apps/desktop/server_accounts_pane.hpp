// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "account_surface_spec.hpp"
#include "quesail/server_accounts.hpp"
#include "workspace_pane.hpp"

#include <QHash>
#include <functional>

class AccountBatchMatrixWidget;
class AccountPermissionSearchBar;
class CompactStackedWidget;
class ExternalIamInfoCard;
class KvAclBuilderWidget;
class QCheckBox;
class QComboBox;
class QFrame;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QSpinBox;
class QStackedWidget;
class QStandardItemModel;
class QToolButton;
class QTreeView;
class RedisAclBuilderWidget;

class ServerAccountsPane final : public WorkspacePane {
    Q_OBJECT
public:
    using ProfileProvider = std::function<std::optional<quesail::ConnectionProfile>()>;
    ServerAccountsPane(const quesail::ConnectionProfile &, const QString &database, ProfileProvider);
    ~ServerAccountsPane() override;
    QJsonObject sessionState() const override;
    void restoreState(const QJsonObject &);
    void refresh();

private:
    using Profile = quesail::ConnectionProfile;
    using Catalog = quesail::ServerAccountCatalog;
    using Details = quesail::ServerAccountDetails;
    using Principal = quesail::ServerPrincipal;
    using Change = quesail::ServerAccountChange;
    struct Result {
        QString error, notice, issuedCredential;
        std::optional<Catalog> catalog;
        std::optional<Details> details;
        QStringList choices;
        quesail::AccountTablespaces tablespaces;
        quesail::QueryResult queryResult;
    };
    using Read = std::function<Result(quesail::Database &, const Profile &, const quesail::Cancellation &)>;
    using Done = std::function<void(const Result &)>;

    void dispatch(Read, Done, bool softDetailRead = false);
    void refreshThemeStyles();
    void setRealm(quesail::AccountRealm, bool refresh);
    void installCatalog(const Catalog &, const QString &preferred = {});
    void rebuild(const QString &preferred = {});
    void selectPrincipal(bool read = true);
    void applyDetailsToView(const QString &key, const Details &details);
    const Principal *selected() const;
    void updateActions();
    void updateScope();
    void scopeChanged();
    void loadObjects();
    void principalAction(quesail::AccountAction, quesail::PrincipalKind = quesail::PrincipalKind::User);
    void permissionAction(quesail::AccountAction);
    void confirmBatch(QVector<Change> changes);
    void openCloneDialog();
    void openDiffDialog();
    void openPgRlsDialog();

    Profile previewProfile_;
    ProfileProvider authenticate_;
    quesail::AccountEngine engine_;
    quesail::AccountRealm realm_ = quesail::AccountRealm::Database;
    quesail::AccountSurfaceSpec spec_;
    Catalog catalog_;
    QHash<QString, Details> detailsCache_;
    quesail::Cancellation cancel_;
    bool busy_ = false, detailBusy_ = false, loaded_ = false, writable_ = false;
    bool genericJdbc_ = false;
    quint64 detailRequestSeq_ = 0;
    QStringList ignite2Known_;
    bool updating_ = false;
    QString displayedKey_, objectDirectory_;

    QLineEdit *filter_{};
    QComboBox *type_{}, *realmChoice_{}, *scope_{}, *privilege_{}, *schema_{}, *object_{}, *role_{};
    QLineEdit *qualifier_{};
    QTreeView *view_{};
    QStandardItemModel *model_{};
    QPlainTextEdit *permissions_{};
    QWidget *leftCard_{}, *identityCard_{}, *permCard_{}, *editorCard_{}, *statusRow_{}, *detailStatusRow_{};
    QLabel *driverIconLabel_{}, *status_{}, *summary_{}, *detailStatus_{}, *connectionLabel_{}, *description_{};
    QLabel *familyBadge_{}, *permCountBadge_{}, *schemaLabel_{}, *objectLabel_{};
    QLabel *readOnlyBadge_ = nullptr;
    QFrame *editorDivider_{};
    QCheckBox *option_{}, *managementTls_{};
    QSpinBox *managementPort_{};
    QWidget *editor_{};
    CompactStackedWidget *rbacModeStack_{}, *editorStack_{};
    AccountBatchMatrixWidget *batchMatrix_{};
    AccountPermissionSearchBar *permSearch_{};
    RedisAclBuilderWidget *redisBuilder_{};
    KvAclBuilderWidget *kvBuilder_{};
    ExternalIamInfoCard *externalCard_{};
    QToolButton *refresh_{}, *newUser_{}, *newRole_{}, *external_{};
    QToolButton *cloneBtn_{}, *diffBtn_{}, *rlsBtn_{};
    QToolButton *rename_{}, *password_{}, *drop_{}, *enable_{}, *disable_{};
    QToolButton *grant_{}, *revoke_{}, *deny_{};
};
