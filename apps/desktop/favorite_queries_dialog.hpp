// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/database_types.hpp"
#include "quesail/query_snippets.hpp"

#include <QHash>
#include <QString>
#include <QStringList>
#include <QVector>

class QFrame;
class QLabel;
class QListWidget;
class QListWidgetItem;
class QStackedWidget;
class QTableWidget;
class QTableWidgetItem;

namespace quesail::ui {

/**
 * Context binding a FavoriteQueriesDialog to an optional LocalStore and active connection.
 */
struct FavoriteQueriesContext {
    QString storePath;
    QString profileId;
    QString profileName;
    QString database;
    DatabaseKind kind = DatabaseKind::Unknown;
};

/**
 * 4-theme card dialog for browsing, filtering, managing, parameterizing, and
 * quick-running favorite SQL queries backed by QuerySnippetLibrary.
 */
class FavoriteQueriesDialog : public Dialog {
    Q_OBJECT

public:
    explicit FavoriteQueriesDialog(const FavoriteQueriesContext &context = {},
                                   QWidget *parent = nullptr);

    /**
     * Opens a heap-allocated modeless dialog configured with Qt::WA_DeleteOnClose.
     */
    static FavoriteQueriesDialog *openModeless(const FavoriteQueriesContext &context,
                                               QWidget *parent = nullptr);

    void setLibrary(const QuerySnippetLibrary &library);
    QuerySnippetLibrary library() const { return library_; }
    void reloadFromStore();

    int visibleFavoriteCount() const;
    bool selectFavoriteById(const QString &id);
    QString selectedFavoriteId() const { return selectedId_; }
    QString resolvedPreviewSql() const;

signals:
    void insertSqlRequested(const QString &sql);
    void runSqlRequested(const QString &sql);
    void libraryChanged();

private:
    void buildUi();
    void applyCardStyles();
    void refreshList();
    void refreshDetailPane();
    void rebuildParamTable(const QString &sql);
    void updateSqlPreview();
    void updateHeaderBadge();
    void updateStatus(const QString &text, const QString &tone = {});

    void beginCreateFavorite();
    void beginEditFavorite();
    void saveEditorForm();
    void cancelEditorForm();
    void archiveSelectedFavorite();
    void emitInsertSql();
    void emitRunSql();

    const QuerySnippet *findFavorite(const QString &id) const;
    QString effectiveProfileId() const;
    QString effectiveDatabase() const;

    FavoriteQueriesContext context_;
    QuerySnippetLibrary library_;
    QString selectedId_;
    QString editingId_;
    bool creatingNew_ = false;
    bool updatingParams_ = false;
    QStringList currentParamNames_;
    QHash<QString, QHash<QString, QString>> paramValuesById_;
    QVector<QFrame *> cards_;

    // Header widgets
    QLabel *headerSubtitle_ = nullptr;
    QLabel *modeBadge_ = nullptr;
    QLabel *countBadge_ = nullptr;
    PushButton *refreshBtn_ = nullptr;

    // Left list widgets
    TextInput *searchInput_ = nullptr;
    CheckBox *scopeOnlyCheck_ = nullptr;
    QListWidget *listWidget_ = nullptr;
    PushButton *addBtn_ = nullptr;
    PushButton *editBtn_ = nullptr;
    PushButton *deleteBtn_ = nullptr;

    // Right stacked views
    QStackedWidget *detailStack_ = nullptr;
    QLabel *detailTitle_ = nullptr;
    QLabel *detailScopeBadge_ = nullptr;
    QLabel *detailDesc_ = nullptr;
    CheckBox *substitutePreviewCheck_ = nullptr;
    MultiLineInput *sqlPreview_ = nullptr;
    QLabel *paramCountBadge_ = nullptr;
    QTableWidget *paramTable_ = nullptr;

    // Inline editor form widgets
    QLabel *formTitle_ = nullptr;
    TextInput *formNameInput_ = nullptr;
    TextInput *formDescInput_ = nullptr;
    MultiLineInput *formSqlInput_ = nullptr;
    QLabel *formHintLabel_ = nullptr;
    PushButton *formSaveBtn_ = nullptr;
    PushButton *formCancelBtn_ = nullptr;

    // Footer widgets
    SingleLineStatusLabel *statusLabel_ = nullptr;
    PushButton *insertBtn_ = nullptr;
    PushButton *runBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
