// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "workspace_pane.hpp"
#include "quesail/fulltext_data_search.hpp"
#include "quesail/types.hpp"

#include <QVector>
#include <functional>
#include <optional>

class QLabel;
class QProgressBar;
class QTreeWidget;

namespace quesail::ui {

class Button;
class CheckBox;
class NumberInput;
class PushButton;
class Select;
class TaskScope;
class TextInput;

class FullTextDataSearchPane final : public WorkspacePane {
    Q_OBJECT

public:
    using ResolveProfile = std::function<std::optional<quesail::ConnectionProfile>(const QString &)>;
    using CachedNamespaces = std::function<QVector<quesail::CatalogNode>(const QString &)>;

    FullTextDataSearchPane(const QVector<quesail::ConnectionProfile> &profiles,
                           ResolveProfile resolveProfile = {},
                           CachedNamespaces cachedNamespaces = {},
                           const QString &initialProfileId = {},
                           const QString &initialDatabase = {},
                           const QString &initialSchema = {},
                           QWidget *parent = nullptr);
    ~FullTextDataSearchPane() override;

    QJsonObject sessionState() const override;

    void setInitialScope(const QString &profileId,
                         const QString &database = {},
                         const QString &schema = {});
    void refreshConnections(const QVector<quesail::ConnectionProfile> &profiles,
                            const QString &activeProjectId = {},
                            const QVector<quesail::ConnectionProject> &projects = {});
    void triggerScopeRefresh();

    QString currentProfileId() const;
    QString currentDatabase() const;
    QString currentSchema() const;
    int loadedTableCount() const;
    QStringList databaseOptions() const;
    QStringList schemaOptions() const;
    QStringList loadedTableNames() const;

signals:
    void openTableRowRequested(const QString &profileId,
                               const quesail::CatalogNode &table,
                               const QString &matchedColumn,
                               const QVariant &filterValue);
    void openPreviewSqlRequested(const QString &profileId,
                                 const QString &database,
                                 const QString &schema,
                                 const QString &sql);

private:
    enum class MetaTask { NamespacesAndTables, SchemasAndTables, TablesOnly };

    void onConnectionChanged();
    void onDatabaseChanged();
    void onSchemaChanged();
    void updateNamespaceControls();
    void seedNamespacesFromCache(const QString &profileId,
                                 const QString &preferredDb,
                                 const QString &preferredSchema);
    void populateSelect(Select *select,
                        const QString &allLabel,
                        const QStringList &items,
                        const QString &selectedValue);
    void startMetaLoad(MetaTask task,
                       const QString &preferredDb = {},
                       const QString &preferredSchema = {});
    void startSearchAsync();
    void stopSearch();
    void cancelMetaLoad();
    void rebuildTableChecklist();
    void filterTableChecklist();
    void setAllTablesChecked(bool checked);
    void openSelectedMatch(bool openSql);
    quesail::ConnectionProfile currentProfile(bool *ok = nullptr) const;
    std::optional<quesail::ConnectionProfile> resolveAuthenticatedProfile(const quesail::ConnectionProfile &base);
    QVector<quesail::CatalogNode> selectedTableNodes() const;
    void setSearchBusy(bool busy);
    void setMetaBusy(bool busy);
    void syncWorkspaceIdentity();

    QVector<quesail::ConnectionProfile> profiles_;
    ResolveProfile resolveProfile_;
    CachedNamespaces cachedNamespaces_;
    QVector<quesail::CatalogNode> loadedTables_;
    QVector<quesail::FullTextDataMatch> matches_;

    TaskScope *taskScope_ = nullptr;
    bool searchBusy_ = false;
    bool metaBusy_ = false;
    bool hasDatabase_ = false;
    bool hasSchema_ = false;
    bool initializing_ = true;

    Select *connectionSelect_ = nullptr;
    QLabel *databaseLabel_ = nullptr;
    Select *databaseSelect_ = nullptr;
    QLabel *schemaLabel_ = nullptr;
    Select *schemaSelect_ = nullptr;
    TextInput *tableFilterInput_ = nullptr;
    Button *selectAllBtn_ = nullptr;
    Button *clearAllBtn_ = nullptr;
    QTreeWidget *tableList_ = nullptr;

    TextInput *queryInput_ = nullptr;
    Select *matchModeSelect_ = nullptr;
    Select *columnScopeSelect_ = nullptr;
    CheckBox *caseSensitiveCheck_ = nullptr;
    NumberInput *perTableLimit_ = nullptr;
    PushButton *searchBtn_ = nullptr;
    Button *stopBtn_ = nullptr;
    QProgressBar *progressBar_ = nullptr;
    QLabel *statusLabel_ = nullptr;

    QTreeWidget *resultsTree_ = nullptr;
    Button *openRowBtn_ = nullptr;
    Button *openSqlBtn_ = nullptr;
};

} // namespace quesail::ui
