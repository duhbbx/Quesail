// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "application_settings.hpp"
#include "components.hpp"
#include "object_tree.hpp"
#include "quesail/database_types.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/query_library_index.hpp"
#include "quesail/query_snippets.hpp"
#include "workspace_pane.hpp"

#include <QDir>
#include <QFrame>
#include <QLabel>
#include <QPersistentModelIndex>
#include <QPointer>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QTimer>
#include <QToolButton>
#include <QTreeView>
#include <QVector>
#include <functional>

class SqlReadOnlyView;
class QuerySnippetController;

namespace quesail::desktop {

inline constexpr int kQueryLibRoleKey = Qt::UserRole;
inline constexpr int kQueryLibRoleKind = Qt::UserRole + 1;
inline constexpr int kQueryLibRoleGroup = Qt::UserRole + 2;
inline constexpr int kQueryLibRoleProfileId = Qt::UserRole + 3;
inline constexpr int kQueryLibRoleDatabase = Qt::UserRole + 4;
inline constexpr int kQueryLibRoleSchema = Qt::UserRole + 5;
inline constexpr int kQueryLibRoleAbsPath = Qt::UserRole + 6;
inline constexpr int kQueryLibRoleEntryId = Qt::UserRole + 7;

struct QueryScopeKey {
    QString profileId;
    QString database;
    QString schema;
};

QString queryFileName(QString name);
QString askQueryName(QWidget *parent, const QString &initial = {});

using QueryTreeView = quesail::ui::DeferredItemView<QTreeView>;

class QueryLibrary final : public WorkspacePane {
public:
    enum class ViewMode { List, Tree };
    enum class EntryKind { All, File, Snippet };

    static constexpr int connectionColumn = 4;
    static constexpr int previewColumn = 5;
    static constexpr int treePreviewColumn = 3;

    struct Selection {
        QString key;
        EntryKind kind = EntryKind::File;
        QString profileId;
        QString database;
        QString schema;
        QString absPath;
        QString entryId;
    };

    using ScopeCollector = std::function<QVector<QueryScopeKey>(const QString &filterProfileId)>;
    using ProfileNameResolver = std::function<QString(const QString &profileId)>;
    using ProfileDriverResolver = std::function<quesail::DatabaseKind(const QString &profileId)>;

    QueryLibrary(const QString &id, const QString &db, const QString &schemaName, QDir directory,
                 QuerySnippetController &controller, bool canUseSnippets, bool scanAllScopes,
                 ScopeCollector scopeCollector, ProfileNameResolver profileName,
                 ProfileDriverResolver profileDriver);

    QJsonObject sessionState() const override;

    bool scoped(const quesail::QueryFileGroup &file) const;
    static bool scopedTo(const quesail::QueryFileGroup &file, const QueryScopeKey &scope);
    bool isAllConnections() const { return profileId.isEmpty(); }

    void populateGroups(quesail::ui::ContextSelect &picker, bool filter) const;
    void assignFileGroup(const QString &name, const QString &group,
                         quesail::QuerySnippetLibrary &library,
                         const QueryScopeKey &scope) const;
    void assignFileGroup(const QString &name, const QString &group,
                         quesail::QuerySnippetLibrary &library) const;
    void refreshGroups();

    QString connectionName(const QString &pid) const;
    QString connectionDisplayLabel(const QueryScopeKey &scope) const;
    quesail::DatabaseKind driverForProfile(const QString &pid) const;

    void setViewMode(ViewMode mode);
    void refresh(Selection preferred);
    void refresh();
    void showFile(const QString &name, const QueryScopeKey &scope, const QDir &targetFolder);
    void showFilePath(const QString &name, const QueryScopeKey &scope, const QString &absPath,
                      const QString &entryId = {});
    void showFile(const QString &name);
    void fitColumns();
    void installViewportHooks();

    QModelIndex selectedIndex() const;
    Selection selection() const;
    Selection entryAt(const QModelIndex &index) const;

    QString workspaceDir;
    QString storePath;
    QString schema;
    QDir folder;
    QuerySnippetController &controller;
    bool canUseSnippets = false;
    bool scanAllScopesForConnection = false;
    ViewMode viewMode = ViewMode::List;

    QStackedWidget *viewStack = nullptr;
    QStandardItemModel *model = nullptr;
    quesail::ui::ObjectGrid *grid = nullptr;
    QStandardItemModel *treeModel = nullptr;
    QueryTreeView *tree = nullptr;
    quesail::ui::Select *connections = nullptr;
    quesail::ui::TextInput *filter = nullptr;
    quesail::ui::Select *types = nullptr;
    quesail::ui::ContextSelect *groups = nullptr;
    QLabel *hint = nullptr;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    bool selectInTree(const Selection &preferred);
    void fitGridColumns();
    void fitTreeColumns();

    bool fittingColumns_ = false;
    ScopeCollector scopeCollector_;
    ProfileNameResolver profileName_;
    ProfileDriverResolver profileDriver_;
};

class QuerySqlPreview final : public QFrame {
public:
    explicit QuerySqlPreview(QueryLibrary &library);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void applyTheme();
    QAbstractItemView *viewForViewport(QObject *obj) const;
    bool isTrigger(QAbstractItemView *view, const QModelIndex &index) const;
    void cancelPending();
    void leaveTrigger();
    void dismiss();
    void present(QAbstractItemView *view, const QModelIndex &index);
    void showSql(const QString &sql, QString notice = {}, bool copyable = true);

    QueryLibrary &library_;
    QPointer<QWidget> gridViewport_;
    QPointer<QWidget> treeViewport_;
    QPointer<QAbstractItemView> activeView_;
    QLabel *title_ = nullptr;
    QLabel *status_ = nullptr;
    QToolButton *copy_ = nullptr;
    SqlReadOnlyView *editor_ = nullptr;
    QTimer openDelay_;
    QTimer closeDelay_;
    QPersistentModelIndex pending_;
    QPersistentModelIndex current_;
    QString sql_;
    quint64 request_ = 0;
};

QString selectedQueryGroup(QWidget &parent, const QueryLibrary &library);

void createLibraryQuery(QueryLibrary &library, const ApplicationSettings &settings,
                        const quesail::ConnectionProfile *profile,
                        const QueryScopeKey &targetScope, const QDir &targetFolder,
                        quesail::MetadataSnapshotPtr metadata, const QString &storePath);

} // namespace quesail::desktop
