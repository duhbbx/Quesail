// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "application_settings_editor_prefs.hpp"
#include "editor.hpp"
#include "export_paths.hpp"
#include "git_workspace_controller.hpp"
#include "main_window.hpp"
#include "message_dialog.hpp"
#include "metadata_controller.hpp"
#include "navigation_pane.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_snippets.hpp"
#include "query_pane.hpp"
#include "query_snippet_controller.hpp"
#include "saved_sql_target_store.hpp"
#include "script_repo_dock.hpp"
#include "script_repo_sidebar.hpp"
#include "search_highlights.hpp"

#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QHash>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonValue>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPersistentModelIndex>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSet>
#include <QShortcut>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QTemporaryDir>
#include <QThreadPool>
#include <algorithm>
#include <functional>
#include <sqlite3.h>

namespace {
using quesail::DatabaseKind;
using Icon = quesail::ui::QuickActionIcon;

constexpr int kRoleKey = Qt::UserRole;
constexpr int kRoleKind = Qt::UserRole + 1;
constexpr int kRoleGroup = Qt::UserRole + 2;
constexpr int kRoleProfileId = Qt::UserRole + 3;
constexpr int kRoleDatabase = Qt::UserRole + 4;
constexpr int kRoleSchema = Qt::UserRole + 5;
constexpr int kRoleAbsPath = Qt::UserRole + 6;

QString queryFileName(QString name) {
    name = name.trimmed();
    if (name.endsWith(".sql", Qt::CaseInsensitive)) name.chop(4);
    if (name.isEmpty() || name.startsWith('.') || name.size() > 140 ||
        name.contains(QRegularExpression("[\\\\/:*?\"<>|\\x00-\\x1f]")))
        return {};
    return name + ".sql";
}

QString askQueryName(QWidget *parent, const QString &initial = {}) {
    bool accepted = false;
    const auto name = QInputDialog::getText(parent, quesail::trText(QStringLiteral("查询名称")),
                                            quesail::trText(QStringLiteral("名称")),
                                            QLineEdit::Normal, initial, &accepted);
    if (!accepted || name.trimmed().isEmpty()) return {};
    const auto file = queryFileName(name);
    if (file.isEmpty())
        quesail::ui::MessageDialog::warning(parent, quesail::trText(QStringLiteral("查询名称无效")),
                                            quesail::trText(QStringLiteral("请输入不包含路径或保留字符的名称。")));
    return file;
}

struct QueryScopeKey {
    QString profileId;
    QString database;
    QString schema;
};

class QueryLibrary final : public WorkspacePane {
public:
    static constexpr int connectionColumn = 4;
    static constexpr int previewColumn = 5;
    enum class EntryKind { All, File, Snippet };
    struct Selection {
        QString key;
        EntryKind kind = EntryKind::File;
        QString profileId;
        QString database;
        QString schema;
        QString absPath;
    };

    using ScopeCollector = std::function<QVector<QueryScopeKey>(const QString &filterProfileId)>;
    using ProfileNameResolver = std::function<QString(const QString &profileId)>;
    using ProfileDriverResolver = std::function<DatabaseKind(const QString &profileId)>;

    QueryLibrary(const QString &id, const QString &db, const QString &schemaName, QDir directory,
                 QuerySnippetController &controller, bool canUseSnippets, bool scanAllScopes,
                 ScopeCollector scopeCollector, ProfileNameResolver profileName,
                 ProfileDriverResolver profileDriver)
        : schema(schemaName),
          folder(std::move(directory)),
          controller(controller),
          canUseSnippets(canUseSnippets),
          scanAllScopesForConnection(scanAllScopes),
          scopeCollector_(std::move(scopeCollector)),
          profileName_(std::move(profileName)),
          profileDriver_(std::move(profileDriver)) {
        profileId = id;
        database = db;
        setObjectName("queryLibrary");
    }

    QJsonObject sessionState() const override {
        return {{"kind", "queryLibrary"},
                {"profileId", profileId},
                {"database", database},
                {"schema", schema},
                {"group", groups->currentIndex() > 0
                              ? QJsonValue(groups->currentData().toString())
                              : QJsonValue{}}};
    }

    bool scoped(const quesail::QueryFileGroup &file) const {
        return file.profileId == profileId && file.database == database && file.schema == schema;
    }

    static bool scopedTo(const quesail::QueryFileGroup &file, const QueryScopeKey &scope) {
        return file.profileId == scope.profileId && file.database == scope.database && file.schema == scope.schema;
    }

    bool isAllConnections() const { return profileId.isEmpty(); }

    void populateGroups(quesail::ui::ContextSelect &picker, bool filter) const {
        if (filter) picker.addItem(quesail::trText(QStringLiteral("全部分组")));
        picker.addItem(quesail::trText(QStringLiteral("未分组")), QString{});
        const auto &library = controller.library();
        const auto icon = quesail::ui::quickActionIcon(Icon::Folder, false);
        for (const auto &group : library.groups) {
            if (isAllConnections() ||
                (group.profileId == profileId && (scanAllScopesForConnection || group.database == database))) {
                picker.addTreeItem(icon, group.name, library.groupPath(group.id), group.id, group.parentId);
            }
        }
    }

    void assignFileGroup(const QString &name, const QString &group,
                         quesail::QuerySnippetLibrary &library,
                         const QueryScopeKey &scope) const {
        library.files.erase(std::remove_if(library.files.begin(), library.files.end(),
                                           [&](const auto &entry) {
                                               return scopedTo(entry, scope) && entry.fileName == name;
                                           }),
                            library.files.end());
        if (!group.isEmpty())
            library.files.push_back({scope.profileId, scope.database, scope.schema, name, group});
    }

    void assignFileGroup(const QString &name, const QString &group,
                         quesail::QuerySnippetLibrary &library) const {
        assignFileGroup(name, group, library, {profileId, database, schema});
    }

    void refreshGroups() {
        const auto current = groups->currentData();
        const QSignalBlocker blocker(groups);
        groups->clear();
        populateGroups(*groups, true);
        groups->setCurrentIndex(qMax(0, groups->findData(current)));
    }

    QString connectionDisplayLabel(const QueryScopeKey &scope) const {
        QString connName = profileName_ ? profileName_(scope.profileId) : scope.profileId;
        if (connName.isEmpty())
            connName = scope.profileId;
        QStringList parts{connName};
        if (!scope.database.isEmpty())
            parts << scope.database;
        if (!scope.schema.isEmpty() && scope.schema != scope.database)
            parts << scope.schema;
        return parts.join(QStringLiteral(" / "));
    }

    DatabaseKind driverForProfile(const QString &pid) const {
        return profileDriver_ ? profileDriver_(pid) : DatabaseKind::PostgreSQL;
    }

    void refresh(Selection preferred) {
        const auto &library = controller.library();
        const auto text = filter->text().trimmed();
        const auto type = static_cast<EntryKind>(types->currentData().toInt());
        QSet<QString> visibleGroups;
        if (groups->currentIndex() > 0) {
            const auto selected = groups->currentData().toString();
            visibleGroups.insert(selected);
            if (!selected.isEmpty()) {
                for (int depth = 1; depth < 3; ++depth) {
                    for (const auto &group : library.groups) {
                        if (visibleGroups.contains(group.parentId))
                            visibleGroups.insert(group.id);
                    }
                }
            }
        }
        const auto matchesGroup = [&](const QString &group) {
            return visibleGroups.isEmpty() || visibleGroups.contains(group);
        };

        QVector<QueryScopeKey> scopesToScan;
        if (!isAllConnections() && !scanAllScopesForConnection) {
            scopesToScan.append({profileId, database, schema});
        } else if (scopeCollector_) {
            scopesToScan = scopeCollector_(profileId);
        }

        model->removeRows(0, model->rowCount());
        int selected = 0;
        const auto append = [&](const Selection &entry, const QString &name, const QString &group,
                                const QString &detail, const QString &modified, const QString &connLabel) {
            if (entry.key == preferred.key && entry.kind == preferred.kind &&
                (preferred.profileId.isEmpty() || entry.profileId == preferred.profileId)) {
                selected = model->rowCount();
            }
            const bool snippet = entry.kind == EntryKind::Snippet;
            auto *item = new QStandardItem(quesail::ui::quickActionIcon(snippet ? Icon::Outline : Icon::Query, false), name);
            item->setData(entry.key, kRoleKey);
            item->setData(static_cast<int>(entry.kind), kRoleKind);
            item->setData(group, kRoleGroup);
            item->setData(entry.profileId, kRoleProfileId);
            item->setData(entry.database, kRoleDatabase);
            item->setData(entry.schema, kRoleSchema);
            item->setData(entry.absPath, kRoleAbsPath);
            item->setToolTip(Qt::convertFromPlainText(detail));
            auto *preview = new QStandardItem(quesail::ui::quickActionIcon(Icon::Views, false),
                                              quesail::trText(QStringLiteral("预览")));
            preview->setAccessibleText(quesail::trText(QString("预览 %1 的 SQL")).arg(name));
            model->appendRow({item,
                              new QStandardItem(quesail::trText(snippet ? QStringLiteral("查询片段") : QStringLiteral("SQL 文件"))),
                              new QStandardItem(group.isEmpty() ? quesail::trText(QStringLiteral("未分组")) : library.groupPath(group)),
                              new QStandardItem(modified),
                              new QStandardItem(connLabel),
                              preview});
        };

        if (type != EntryKind::Snippet) {
            QSet<QString> seenPaths;
            for (const auto &scope : scopesToScan) {
                QDir scopeDir = (!isAllConnections() && !scanAllScopesForConnection)
                                    ? folder
                                    : QDir(quesail::queryLibraryDirectory(workspaceDir, scope.profileId, scope.database, scope.schema));
                const QString canonicalDir = QDir::cleanPath(scopeDir.absolutePath());
                if (seenPaths.contains(canonicalDir) || !scopeDir.exists())
                    continue;
                seenPaths.insert(canonicalDir);

                QHash<QString, QString> fileGroups;
                for (const auto &file : library.files) {
                    if (scopedTo(file, scope))
                        fileGroups.insert(file.fileName, file.groupId);
                }
                const QString connLabel = connectionDisplayLabel(scope);
                for (const auto &file : scopeDir.entryInfoList({"*.sql"}, QDir::Files | QDir::NoSymLinks,
                                                               QDir::Name | QDir::IgnoreCase)) {
                    const auto group = fileGroups.value(file.fileName());
                    if ((text.isEmpty() || file.fileName().contains(text, Qt::CaseInsensitive) ||
                         connLabel.contains(text, Qt::CaseInsensitive)) &&
                        matchesGroup(group)) {
                        append({file.fileName(), EntryKind::File, scope.profileId, scope.database,
                                scope.schema, file.absoluteFilePath()},
                               file.completeBaseName(), group, file.absoluteFilePath(),
                               file.lastModified().toString("yyyy-MM-dd HH:mm"), connLabel);
                    }
                }
            }
        }
        if (type != EntryKind::File && canUseSnippets) {
            for (const auto &snippet : library.snippets) {
                if (snippet.archived)
                    continue;
                const bool scopeMatches = isAllConnections()
                                              ? true
                                              : (snippet.profileId == profileId &&
                                                 (scanAllScopesForConnection || snippet.database == database));
                if (!scopeMatches || !matchesGroup(snippet.groupId))
                    continue;
                const QueryScopeKey scope{snippet.profileId, snippet.database, QString()};
                const QString connLabel = connectionDisplayLabel(scope);
                if (text.isEmpty() || snippet.name.contains(text, Qt::CaseInsensitive) ||
                    snippet.description.contains(text, Qt::CaseInsensitive) ||
                    connLabel.contains(text, Qt::CaseInsensitive)) {
                    append({snippet.id, EntryKind::Snippet, snippet.profileId, snippet.database, QString(), QString()},
                           snippet.name, snippet.groupId, snippet.description, {}, connLabel);
                }
            }
        }
        if (model->rowCount()) {
            grid->selectRow(selected);
            if (!preferred.key.isEmpty())
                grid->scrollTo(model->index(selected, 0));
        }
        hint->setText(model->rowCount() ? quesail::trText(QString("%1 条查询")).arg(model->rowCount())
                                        : quesail::trText(QStringLiteral("没有匹配的查询")));
    }

    void refresh() { refresh(selection()); }

    void showFile(const QString &name, const QueryScopeKey &scope, const QDir &targetFolder) {
        Selection pref{name, EntryKind::File, scope.profileId, scope.database, scope.schema,
                       targetFolder.filePath(name)};
        refresh(pref);
        const auto cur = selection();
        if (cur.kind == EntryKind::File && cur.key == name &&
            (scope.profileId.isEmpty() || cur.profileId == scope.profileId))
            return;
        const QSignalBlocker typeBlock(types), groupBlock(groups), filterBlock(filter);
        types->setCurrentIndex(0);
        groups->setCurrentIndex(0);
        if (!name.contains(filter->text().trimmed(), Qt::CaseInsensitive))
            filter->clear();
        refresh(pref);
    }

    void showFile(const QString &name) {
        showFile(name, {profileId, database, schema}, folder);
    }

    QModelIndex selectedIndex() const { return grid->currentIndex().siblingAtColumn(0); }
    Selection selection() const { return entryAt(selectedIndex()); }

    Selection entryAt(const QModelIndex &index) const {
        if (!index.isValid())
            return {};
        const auto item = index.siblingAtColumn(0);
        return {item.data(kRoleKey).toString(),
                static_cast<EntryKind>(item.data(kRoleKind).toInt()),
                item.data(kRoleProfileId).toString(),
                item.data(kRoleDatabase).toString(),
                item.data(kRoleSchema).toString(),
                item.data(kRoleAbsPath).toString()};
    }

    QString workspaceDir;
    QString schema;
    QDir folder;
    QuerySnippetController &controller;
    bool canUseSnippets = false;
    bool scanAllScopesForConnection = false;
    QStandardItemModel *model = nullptr;
    quesail::ui::ObjectGrid *grid = nullptr;
    quesail::ui::Select *connections = nullptr;
    quesail::ui::TextInput *filter = nullptr;
    quesail::ui::Select *types = nullptr;
    quesail::ui::ContextSelect *groups = nullptr;
    QLabel *hint = nullptr;

private:
    ScopeCollector scopeCollector_;
    ProfileNameResolver profileName_;
    ProfileDriverResolver profileDriver_;
};

class QuerySqlPreview final : public QFrame {
public:
    QuerySqlPreview(QueryLibrary &library)
        : QFrame(&library), library_(library) {
        setObjectName("querySqlPreview");
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(10, 8, 10, 10);
        layout->setSpacing(6);
        auto *header = new QHBoxLayout;
        title_ = new QLabel(this);
        title_->setObjectName("querySqlPreviewTitle");
        title_->setTextFormat(Qt::PlainText);
        title_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        header->addWidget(title_, 1);
        copy_ = new quesail::ui::Button(quesail::trText(QStringLiteral("复制 SQL")), "copyQueryPreview", Icon::Copy, this);
        copy_->setFocusPolicy(Qt::StrongFocus);
        header->addWidget(copy_);
        layout->addLayout(header);
        editor_ = new SqlReadOnlyView(this);
        editor_->setObjectName("querySqlPreviewEditor");
        editor_->setAccessibleName(quesail::trText(QStringLiteral("SQL 预览")));
        editor_->setDatabaseKind(DatabaseKind::PostgreSQL);
        editor_->setFormattingEnabled(false);
        editor_->setContextMenuPolicy(Qt::NoContextMenu);
        layout->addWidget(editor_, 1);
        status_ = new QLabel(this);
        status_->setObjectName("muted");
        status_->setTextFormat(Qt::PlainText);
        status_->setWordWrap(true);
        layout->addWidget(status_);

        quesail::ui::bindThemeRefresh(this, [this] { applyTheme(); });
        applyTheme();

        openDelay_.setSingleShot(true);
        openDelay_.setInterval(280);
        closeDelay_.setSingleShot(true);
        closeDelay_.setInterval(260);
        connect(&openDelay_, &QTimer::timeout, this, [this] { present(pending_); });
        connect(&closeDelay_, &QTimer::timeout, this, [this] {
            if (!underMouse()) dismiss();
        });
        connect(copy_, &QToolButton::clicked, this, [this] {
            QApplication::clipboard()->setText(sql_);
            copy_->setText(quesail::trText(QStringLiteral("已复制")));
        });
        auto *escape = new QShortcut(QKeySequence(Qt::Key_Escape), this);
        escape->setContext(Qt::WidgetWithChildrenShortcut);
        connect(escape, &QShortcut::activated, this, [this] {
            dismiss();
            library_.grid->setFocus();
        });

        auto *grid = library_.grid;
        viewport_ = grid->viewport();
        viewport_->setMouseTracking(true);
        grid->installEventFilter(this);
        viewport_->installEventFilter(this);
        library_.installEventFilter(this);
        installEventFilter(this);
        connect(grid, &QTableView::clicked, this, [this](const QModelIndex &index) { present(index); });
        connect(grid, &QTableView::activated, this, [this](const QModelIndex &index) {
            if (!isTrigger(index)) return;
            present(index);
            if (isVisible()) editor_->setFocus(Qt::OtherFocusReason);
        });
        connect(grid->verticalScrollBar(), &QScrollBar::valueChanged, this, [this] { dismiss(); });
        connect(grid->horizontalScrollBar(), &QScrollBar::valueChanged, this, [this] { dismiss(); });
        connect(library_.model, &QAbstractItemModel::rowsAboutToBeRemoved, this, [this] { dismiss(); });
        hide();
    }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (watched == viewport_ && event->type() == QEvent::MouseMove) {
            const auto index = library_.grid->indexAt(static_cast<QMouseEvent *>(event)->pos());
            const bool preview = isTrigger(index);
            if (preview) {
                viewport_->setCursor(Qt::PointingHandCursor);
                closeDelay_.stop();
                if (index == current_) cancelPending();
                else if (index != pending_) {
                    pending_ = index;
                    openDelay_.start();
                }
            } else {
                viewport_->unsetCursor();
                leaveTrigger();
            }
        } else if (event->type() == QEvent::Leave && (watched == viewport_ || watched == this)) {
            if (watched == viewport_) viewport_->unsetCursor();
            leaveTrigger();
        } else if (watched == this && event->type() == QEvent::Enter) {
            cancelPending();
            closeDelay_.stop();
        } else if (watched == &library_ && (event->type() == QEvent::Hide || event->type() == QEvent::Resize)) {
            dismiss();
        } else if (watched == library_.grid && event->type() == QEvent::KeyPress && isVisible() &&
                   static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape) {
            dismiss();
            return true;
        }
        return false;
    }

private:
    void applyTheme() {
        const auto &c = quesail::activeThemeSpec().colors;
        setStyleSheet(QStringLiteral(
            "QFrame#querySqlPreview { background:%1; border:1px solid %2; border-radius:8px; }"
            "QLabel#querySqlPreviewTitle { font-weight:600; color:%3; }"
            "QPlainTextEdit#querySqlPreviewEditor { border:1px solid %4; border-radius:4px; }")
                          .arg(c.bgSurface, c.border, c.textPrimary, c.borderSubtle));
    }

    static bool isTrigger(const QModelIndex &index) {
        return index.isValid() && index.column() == QueryLibrary::previewColumn;
    }

    void cancelPending() {
        pending_ = QPersistentModelIndex{};
        openDelay_.stop();
    }

    void leaveTrigger() {
        cancelPending();
        if (isVisible() && !closeDelay_.isActive()) closeDelay_.start();
    }

    void dismiss() {
        cancelPending();
        closeDelay_.stop();
        current_ = QPersistentModelIndex{};
        sql_.clear();
        ++request_;
        hide();
    }

    void present(const QModelIndex index) {
        if (!isTrigger(index) || !library_.isVisible()) return;
        cancelPending();
        closeDelay_.stop();
        if (isVisible() && current_ == index) return;

        const auto cell = library_.grid->visualRect(index).intersected(library_.grid->viewport()->rect());
        if (cell.isEmpty()) return;
        const QRect anchor(library_.grid->viewport()->mapTo(&library_, cell.topLeft()), cell.size());
        const auto area = library_.rect().adjusted(8, 8, -8, -8);
        const int below = area.bottom() - anchor.bottom(), above = anchor.top() - area.top();
        const bool useBelow = below >= 296 || below >= above;
        const int width = qMin(560, area.width()), height = qMin(296, (useBelow ? below : above) - 4);
        if (width < 180 || height < 104) return;
        setGeometry(qBound(area.left(), anchor.right() - width + 1, area.right() - width + 1),
                    useBelow ? anchor.bottom() + 4 : anchor.top() - height - 4, width, height);
        const auto name = index.siblingAtColumn(0).data().toString();
        title_->setText(title_->fontMetrics().elidedText(name, Qt::ElideRight, width - 132));
        title_->setToolTip(name);
        current_ = index;
        sql_.clear();
        copy_->setText(quesail::trText(QStringLiteral("复制 SQL")));
        copy_->setEnabled(false);

        const auto entry = library_.entryAt(index);
        editor_->setDatabaseKind(library_.driverForProfile(entry.profileId));
        editor_->setSourceSql({});
        status_->setText(quesail::trText(QStringLiteral("正在读取 SQL…")));
        status_->show();
        raise();
        show();

        const auto request = ++request_;
        if (entry.kind == QueryLibrary::EntryKind::Snippet) {
            const auto &snippets = library_.controller.library().snippets;
            const auto snippet = std::find_if(snippets.cbegin(), snippets.cend(),
                                              [&](const auto &candidate) { return candidate.id == entry.key; });
            if (snippet != snippets.cend()) showSql(snippet->sql);
            else showSql({}, quesail::trText(QStringLiteral("查询片段已不可用")));
            return;
        }

        const QString path = !entry.absPath.isEmpty() ? entry.absPath : library_.folder.filePath(entry.key);
        QThreadPool::globalInstance()->start([guard = QPointer<QuerySqlPreview>(this), request, path] {
            QString sql, notice;
            bool copyable = true;
            try {
                const QFileInfo file(path);
                if (!file.isFile() || file.isSymLink()) throw std::runtime_error("查询文件已不可用");
                if (file.size() > quesail::defaultScriptBytes) {
                    sql = quesail::readScriptPrefix(path);
                    notice = quesail::trText(QStringLiteral("文件超过 4 MiB，仅预览开头。打开 SQL 文件可查看全文。"));
                    copyable = false;
                } else {
                    sql = quesail::readScriptDocument(path).text;
                }
            } catch (const std::exception &error) {
                notice = QString::fromUtf8(error.what());
            }
            QMetaObject::invokeMethod(qApp, [guard, request, sql, notice, copyable] {
                if (guard && guard->request_ == request) guard->showSql(sql, notice, copyable);
            }, Qt::QueuedConnection);
        });
    }

    void showSql(const QString &sql, QString notice = {}, bool copyable = true) {
        constexpr int previewLimit = 16000;
        auto visibleSql = sql.left(previewLimit);
        if (sql.size() > previewLimit) {
            if (visibleSql.at(visibleSql.size() - 1).isHighSurrogate()) visibleSql.chop(1);
            if (notice.isEmpty()) notice = quesail::trText(QStringLiteral("仅显示 SQL 开头，复制可获取全文。"));
        }
        if (sql.isEmpty() && notice.isEmpty()) notice = quesail::trText(QStringLiteral("此查询没有 SQL 内容。"));
        sql_ = copyable ? sql : QString{};
        copy_->setEnabled(!sql_.isEmpty());
        editor_->setSourceSql(visibleSql);
        status_->setText(notice);
        status_->setVisible(!notice.isEmpty());
    }

    QueryLibrary &library_;
    QPointer<QWidget> viewport_;
    QLabel *title_, *status_;
    QToolButton *copy_;
    SqlReadOnlyView *editor_;
    QTimer openDelay_, closeDelay_;
    QPersistentModelIndex pending_, current_;
    QString sql_;
    quint64 request_ = 0;
};

QString selectedGroup(QWidget &parent, const QueryLibrary &library) {
    quesail::ui::Dialog dialog(&parent);
    dialog.setWindowTitle(quesail::trText(QStringLiteral("移动到查询分组")));
    auto *layout = new QVBoxLayout(&dialog);
    auto *picker = new quesail::ui::ContextSelect(&dialog, quesail::ui::ContextSelect::View::Tree);
    picker->setObjectName("moveQueryGroup");
    picker->setSearchPlaceholder(quesail::trText(QStringLiteral("搜索分组…")));
    library.populateGroups(*picker, false);
    picker->setCurrentIndex(qMax(0, picker->findData(library.selectedIndex().data(kRoleGroup))));
    layout->addWidget(picker);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(quesail::trText(QStringLiteral("移动")));
    buttons->button(QDialogButtonBox::Cancel)->setText(quesail::trText(QStringLiteral("取消")));
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted) return {};
    const auto group = picker->currentData().toString();
    return group.isEmpty() ? QStringLiteral("") : group;
}

void createLibraryQuery(QueryLibrary &library, const ApplicationSettings &settings,
                        const quesail::ConnectionProfile *profile,
                        const QueryScopeKey &targetScope, const QDir &targetFolder,
                        quesail::MetadataSnapshotPtr metadata, const QString &storePath) {
    quesail::ui::Dialog dialog(&library);
    dialog.setObjectName("newLibraryQueryDialog");
    dialog.setWindowTitle(quesail::trText(QStringLiteral("新建查询语句")));
    dialog.resize(720, 470);
    auto *layout = new QVBoxLayout(&dialog);
    auto *fields = new QFormLayout;
    auto *name = new quesail::ui::TextInput;
    name->setObjectName("newLibraryQueryName");
    fields->addRow(quesail::trText(QStringLiteral("名称")), name);
    layout->addLayout(fields);

    auto *editor = new SqlEditor(&dialog);
    editor->setObjectName("newLibraryQuerySql");
    editor->setAccessibleName(quesail::trText(QStringLiteral("SQL 语句")));
    editor->setPlaceholderText(quesail::trText(QStringLiteral("输入 SQL…")));
    if (profile) editor->setDatabaseContext(*profile, targetScope.database, targetScope.schema);
    editor->setMetadataSnapshot(std::move(metadata));
    editor->setQuerySafetyPolicy(settings.querySafety);
    editor->applyPreferences(settings);
    layout->addWidget(editor, 1);

    auto *error = new QLabel;
    error->setObjectName("newLibraryQueryError");
    error->setTextFormat(Qt::PlainText);
    error->setWordWrap(true);
    error->hide();
    layout->addWidget(error);
    auto *buttons = new quesail::ui::FormButtons(&dialog);
    auto *save = buttons->button(QDialogButtonBox::Save);
    save->setEnabled(false);
    layout->addWidget(buttons);
    const auto edited = [=] {
        error->hide();
        save->setEnabled(!name->text().trimmed().isEmpty() && !editor->document()->isEmpty());
    };
    QObject::connect(name, &QLineEdit::textChanged, &dialog, edited);
    QObject::connect(editor, &QPlainTextEdit::textChanged, &dialog, edited);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    QString savedName;
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const auto filename = queryFileName(name->text());
        try {
            if (filename.isEmpty()) throw std::runtime_error("请输入不含路径或保留字符的名称（最多 140 个字符）。");
            if (editor->document()->characterCount() - 1 > quesail::defaultScriptBytes)
                throw std::runtime_error("SQL 文本超过 4 MiB");
            const auto sql = editor->toPlainText();
            if (sql.trimmed().isEmpty()) throw std::runtime_error("请输入 SQL 语句。");
            QDir dir = targetFolder;
            if (!dir.mkpath(".")) throw std::runtime_error("无法创建查询库目录");
            QTemporaryDir staging(dir.filePath(".new-query-XXXXXX"));
            if (!staging.isValid()) throw std::runtime_error(staging.errorString().toStdString());
            QFile file(staging.filePath("statement.sql"));
            quesail::writeScriptDocument({}, file.fileName(), sql);
            const auto target = dir.filePath(filename);
            if (!file.rename(target)) {
                const QFileInfo info(target);
                if (info.exists() || info.isSymLink()) throw std::runtime_error("查询库中已有同名文件");
                throw std::runtime_error(file.errorString().toStdString());
            }
            const auto group = library.groups->currentData().toString();
            bool assignGroup = !group.isEmpty();
            if (assignGroup && library.isAllConnections()) {
                const auto &groups = library.controller.library().groups;
                const auto it = std::find_if(groups.cbegin(), groups.cend(), [&](const auto &g) {
                    return g.id == group && g.profileId == targetScope.profileId;
                });
                assignGroup = (it != groups.cend());
            }
            if (assignGroup) {
                try {
                    quesail::updateQuerySnippets(storePath,
                                                 [&](auto &data) { library.assignFileGroup(filename, group, data, targetScope); });
                } catch (...) {
                    if (!file.rename(staging.filePath("statement.sql")))
                        throw std::runtime_error("分组未保存，SQL 文件已保存在查询库的未分组列表中。");
                    throw;
                }
            }
            savedName = filename;
            dialog.accept();
        } catch (const std::exception &e) {
            error->setText(QString::fromUtf8(e.what()));
            error->show();
        }
    });
    name->setFocus();
    if (dialog.exec() != QDialog::Accepted) return;
    try {
        library.controller.reload();
    } catch (const std::exception &e) {
        quesail::ui::MessageDialog::warning(&library, quesail::trText(QStringLiteral("刷新查询库失败")),
                                            QString::fromUtf8(e.what()));
    }
    library.showFile(savedName, targetScope, targetFolder);
}

QVector<QueryScopeKey> collectLibraryScopes(const QString &storePath,
                                            const QVector<quesail::ConnectionProfile> &profiles,
                                            const quesail::QuerySnippetLibrary &library,
                                            const MetadataController *metadata,
                                            const QString &filterProfileId) {
    QVector<QueryScopeKey> result;
    QSet<QString> seen;
    auto addScope = [&](const QString &pid, const QString &db, const QString &sc) {
        if (pid.isEmpty())
            return;
        if (!filterProfileId.isEmpty() && pid != filterProfileId)
            return;
        const auto it = std::find_if(profiles.cbegin(), profiles.cend(),
                                     [&](const auto &p) { return p.id == pid; });
        const bool isSqlite = (it != profiles.cend() && it->driver == DatabaseKind::SQLite);
        const QString effDb = isSqlite ? QString() : db;
        const QString effSc = isSqlite ? QString() : sc;
        const QString key = pid + QChar(0x1f) + effDb + QChar(0x1f) + effSc;
        if (seen.contains(key))
            return;
        seen.insert(key);
        result.append({pid, effDb, effSc});
    };

    for (const auto &p : profiles) {
        if (quesail::isNonDatabaseConnection(p.driver))
            continue;
        addScope(p.id, QString(), QString());
        if (!p.database.isEmpty())
            addScope(p.id, p.database, QString());
    }
    for (const auto &f : library.files)
        addScope(f.profileId, f.database, f.schema);
    for (const auto &s : library.snippets)
        addScope(s.profileId, s.database, QString());
    for (const auto &g : library.groups)
        addScope(g.profileId, g.database, QString());
    if (metadata) {
        for (const auto &snap : metadata->cachedSnapshots()) {
            if (snap)
                addScope(snap->profileId, snap->database, snap->schema);
        }
    }

    if (QFileInfo::exists(storePath)) {
        sqlite3 *db = nullptr;
        if (sqlite3_open_v2(storePath.toUtf8().constData(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK && db) {
            sqlite3_stmt *stmt = nullptr;
            const char *sql = "SELECT DISTINCT profile_id, database_name, schema_name FROM scopes WHERE invalidated=0";
            if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) == SQLITE_OK && stmt) {
                while (sqlite3_step(stmt) == SQLITE_ROW) {
                    const auto col = [stmt](int i) {
                        const unsigned char *raw = sqlite3_column_text(stmt, i);
                        return raw ? QString::fromUtf8(reinterpret_cast<const char *>(raw)) : QString();
                    };
                    addScope(col(0), col(1), col(2));
                }
                sqlite3_finalize(stmt);
            }
            sqlite3_close(db);
        }
    }
    return result;
}

} // namespace

void MainWindow::openQueryLibraryFile(const QString &id, const QString &database, const QString &schema,
                                      const QString &file) {
    const QDir directory(quesail::queryLibraryDirectory(dataDirectory_, id, database, schema));
    const QFileInfo info(directory.filePath(file));
    if (file != info.fileName() || !info.isFile() || info.isSymLink()) {
        status_->setText(quesail::trText(QStringLiteral("查询文件已不可用，请刷新查询库。")));
        return;
    }
    const auto canonical = info.canonicalFilePath();
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *pane = dynamic_cast<QueryPane *>(tabs_->widget(i)); pane && pane->script.path == canonical) {
            tabs_->setCurrentIndex(i);
            return;
        }
    }
    QString targetId = id, targetDb = database, targetSchema = schema;
    if (normalizeSavedSqlOpenTarget(preferences_.savedSqlOpenTarget) == QLatin1String("current")) {
        if (auto *cur = dynamic_cast<WorkspacePane *>(tabs_->currentWidget()); cur && !cur->profileId.isEmpty()) {
            targetId = cur->profileId;
            targetDb = cur->database;
            if (auto *q = dynamic_cast<QueryPane *>(cur)) targetSchema = q->schema;
        } else if (connection_->currentIndex() >= 0) {
            targetId = connection_->currentData().toString();
            targetDb.clear();
            targetSchema.clear();
        }
    }
    newQuery({}, targetId, targetDb, quesail::WorkspaceTabKind::Query, targetSchema, true);
    currentPane()->openScriptFile(canonical);
}

void MainWindow::openQueryLibrary(const QString &requestedId, const QString &requestedDb,
                                  const QString &requestedSchema, const QString &requestedGroup) {
    auto id = requestedId;
    auto db = requestedDb;
    auto schema = requestedSchema;
    if (id.isEmpty()) {
        if (auto *selected = navigation_->currentItem()) {
            QString treeProfileId;
            quesail::CatalogNode ctx = selected->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
            treeProfileId = selected->data(0, Qt::UserRole).toString();
            for (auto *item = selected->parent(); item; item = item->parent()) {
                if (treeProfileId.isEmpty())
                    treeProfileId = item->data(0, Qt::UserRole).toString();
                const auto parent = item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
                if (ctx.database.isEmpty()) ctx.database = parent.database;
                if (ctx.schema.isEmpty()) ctx.schema = parent.schema;
            }
            const auto treeProfile = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &p) {
                return p.id == treeProfileId && !quesail::isNonDatabaseConnection(p.driver);
            });
            if (treeProfile != profiles_.cend()) {
                id = treeProfile->id;
                db = ctx.database;
                schema = ctx.schema;
                if (treeProfile->driver != DatabaseKind::SQLite && db.isEmpty())
                    db = treeProfile->database;
            }
        }
    }

    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                      [&id](const auto &entry) { return entry.id == id; });
    if (!id.isEmpty() && profile != profiles_.cend() && profile->driver == DatabaseKind::SQLite) {
        db.clear();
        schema.clear();
    }

    const auto selectGroup = [&requestedGroup](QueryLibrary *pane) {
        if (!requestedGroup.isNull())
            pane->groups->setCurrentIndex(qMax(0, pane->groups->findData(requestedGroup)));
    };
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *pane = dynamic_cast<QueryLibrary *>(tabs_->widget(i));
            pane && pane->profileId == id && pane->database == db && pane->schema == schema) {
            selectGroup(pane);
            pane->refresh();
            tabs_->setCurrentIndex(i);
            return;
        }
    }

    const bool allMode = id.isEmpty();
    const bool supportsSnippets = allMode ||
                                  (profile != profiles_.cend() && quesail::isMySqlFamily(profile->driver) && !db.isEmpty());
    const auto storePath = quesail::localStorePath(dataDirectory_);
    auto scopeCollector = [this, storePath](const QString &filterPid) {
        return collectLibraryScopes(storePath, profiles_, snippets_->library(), metadata_.get(), filterPid);
    };
    auto profileNameResolver = [this](const QString &pid) -> QString {
        const auto it = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                     [&](const auto &p) { return p.id == pid; });
        return it != profiles_.cend() ? it->name : pid;
    };
    auto profileDriverResolver = [this](const QString &pid) -> DatabaseKind {
        const auto it = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                     [&](const auto &p) { return p.id == pid; });
        return it != profiles_.cend() ? it->driver : DatabaseKind::PostgreSQL;
    };

    auto *pane = new QueryLibrary(
        id, db, schema,
        allMode ? QDir(QDir(dataDirectory_).filePath(QStringLiteral("queries")))
                : QDir(quesail::queryLibraryDirectory(dataDirectory_, id, db, schema)),
        *snippets_, supportsSnippets, allMode,
        scopeCollector, profileNameResolver, profileDriverResolver);
    pane->workspaceDir = dataDirectory_;

    auto *layout = new QVBoxLayout(pane);
    auto *tools = new quesail::ui::OverflowStrip;
    auto *row = tools->row();
    quesail::ui::compactToolbarRow(row, 0, 0, 0);
    auto *open = new quesail::ui::Button(quesail::trText(QStringLiteral("打开")), "openSavedQuery", Icon::Open);
    auto *create = new quesail::ui::Button(quesail::trText(QStringLiteral("新建查询语句")), "newLibraryQuery", Icon::NewQuery);
    auto *createSnippet = new quesail::ui::Button(quesail::trText(QStringLiteral("新建片段")), "newLibrarySnippet", Icon::Outline);
    auto *import = new quesail::ui::Button(quesail::trText(QStringLiteral("导入 SQL")), "importSavedQuery", Icon::Import);
    auto *rename = new quesail::ui::Button(quesail::trText(QStringLiteral("重命名")), "renameSavedQuery", Icon::Edit);
    auto *move = new quesail::ui::Button(quesail::trText(QStringLiteral("移动到分组")), "moveSavedQuery", Icon::Folder);
    auto *remove = new quesail::ui::Button(quesail::trText(QStringLiteral("移到废纸篓")), "removeSavedQuery", Icon::Remove);
    auto *createGroup = new quesail::ui::Button(quesail::trText(QStringLiteral("新建分组")), "newLibraryGroup", Icon::NewFolder);
    auto *renameGroup = new quesail::ui::Button(quesail::trText(QStringLiteral("重命名分组")), "renameLibraryGroup", Icon::Edit);
    auto *removeGroup = new quesail::ui::Button(quesail::trText(QStringLiteral("删除空分组")), "removeLibraryGroup", Icon::Remove);
    auto *archived = new quesail::ui::Button(quesail::trText(QStringLiteral("已归档片段")), "archivedLibrarySnippets", Icon::Backup);
    auto *gitManage = new quesail::ui::Button(quesail::trText(QStringLiteral("Git 托管")), "queryLibraryGitInit", Icon::Folder);
    connect(gitManage, &QToolButton::clicked, this, [this] {
        QString r;
        if (initAndMountQueryLibraryGit(this, dataDirectory_, &r) && scriptRepoDock_) {
            scriptRepoDock_->scriptRepos()->mountAndActivateRepo(r, quesail::trText(QStringLiteral("查询库")));
            setScriptRepoDockVisible(true);
        }
    });
    for (auto *snippetAction : {createSnippet, archived})
        snippetAction->setProperty("overflowExcluded", !supportsSnippets || allMode);
    const QList<QToolButton *> actions{open, create, createSnippet, import, rename, move, remove, createGroup, renameGroup, removeGroup, archived, gitManage};
    for (auto *button : actions) row->addWidget(button);
    row->addStretch();
    tools->complete(actions);
    layout->addWidget(tools);

    auto *filters = new QHBoxLayout;
    pane->connections = new quesail::ui::Select;
    pane->connections->setObjectName("queryLibraryConnection");
    pane->connections->setMinimumWidth(130);
    pane->connections->setMaximumWidth(240);
    pane->connections->addItem(quesail::trText(QStringLiteral("全部连接")), QString());
    for (const auto &p : std::as_const(profiles_)) {
        if (!quesail::isNonDatabaseConnection(p.driver))
            pane->connections->addItem(quesail::ui::databaseIcon(p.driver), p.name, p.id);
    }
    pane->connections->setCurrentIndex(qMax(0, pane->connections->findData(id)));
    filters->addWidget(pane->connections);

    pane->filter = new quesail::ui::TextInput;
    pane->filter->setObjectName("queryLibrarySearch");
    pane->filter->setPlaceholderText(supportsSnippets
                                         ? quesail::trText(QStringLiteral("搜索查询名称或片段描述"))
                                         : quesail::trText(QStringLiteral("搜索查询名称")));
    pane->filter->addAction(quesail::ui::quickActionIcon(Icon::Search, false), QLineEdit::LeadingPosition);
    filters->addWidget(pane->filter, 1);

    pane->types = new quesail::ui::Select;
    pane->types->setObjectName("queryLibraryType");
    pane->types->addItem(quesail::trText(QStringLiteral("全部类型")), static_cast<int>(QueryLibrary::EntryKind::All));
    pane->types->addItem(quesail::trText(QStringLiteral("SQL 文件")), static_cast<int>(QueryLibrary::EntryKind::File));
    if (supportsSnippets)
        pane->types->addItem(quesail::trText(QStringLiteral("查询片段")), static_cast<int>(QueryLibrary::EntryKind::Snippet));
    filters->addWidget(pane->types);
    pane->types->setVisible(supportsSnippets);

    pane->groups = new quesail::ui::ContextSelect(nullptr, quesail::ui::ContextSelect::View::Tree);
    pane->groups->setObjectName("queryLibraryGroup");
    pane->groups->setSearchPlaceholder(quesail::trText(QStringLiteral("搜索查询分组…")));
    pane->groups->setMinimumWidth(120);
    pane->groups->setMaximumWidth(280);
    pane->populateGroups(*pane->groups, true);
    selectGroup(pane);
    filters->addWidget(pane->groups);
    layout->addLayout(filters);

    pane->grid = new quesail::ui::ObjectGrid;
    pane->grid->setObjectName("savedQueriesGrid");
    pane->grid->setSelectionBehavior(QAbstractItemView::SelectRows);
    pane->grid->setSelectionMode(QAbstractItemView::SingleSelection);
    pane->grid->setEditTriggers(QAbstractItemView::NoEditTriggers);
    pane->model = new QStandardItemModel(pane->grid);
    pane->model->setHorizontalHeaderLabels({
        quesail::trText(QStringLiteral("名称")),
        quesail::trText(QStringLiteral("类型")),
        quesail::trText(QStringLiteral("分组")),
        quesail::trText(QStringLiteral("修改时间")),
        quesail::trText(QStringLiteral("连接")),
        QStringLiteral("SQL")});
    pane->grid->setModel(pane->model);
    quesail::ui::bindViewSearchHighlight(pane->grid, pane->filter);
    pane->grid->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    pane->grid->setColumnWidth(1, 90);
    pane->grid->setColumnWidth(2, 138);
    pane->grid->setColumnWidth(3, 146);
    pane->grid->setColumnWidth(QueryLibrary::connectionColumn, 168);
    pane->grid->setColumnWidth(QueryLibrary::previewColumn, 86);
    layout->addWidget(pane->grid, 1);
    new QuerySqlPreview(*pane);
    pane->hint = new QLabel;
    pane->hint->setObjectName("muted");
    layout->addWidget(pane->hint);

    const auto openSelected = [this, pane] {
        const auto selected = pane->selection();
        if (selected.key.isEmpty()) return;
        if (selected.kind == QueryLibrary::EntryKind::Snippet) {
            snippets_->edit(selected.profileId, selected.database, {}, {}, selected.key);
            return;
        }
        openQueryLibraryFile(selected.profileId, selected.database, selected.schema, selected.key);
    };
    const auto editableSelection = [this, pane] {
        const auto selected = pane->selection();
        if (selected.key.isEmpty() || selected.kind != QueryLibrary::EntryKind::File)
            return QueryLibrary::Selection{};
        const auto path = QFileInfo(!selected.absPath.isEmpty() ? selected.absPath
                                                                : pane->folder.filePath(selected.key))
                              .canonicalFilePath();
        for (int i = 0; i < tabs_->count(); ++i) {
            if (auto *query = dynamic_cast<QueryPane *>(tabs_->widget(i));
                query && !path.isEmpty() && query->script.path == path) {
                status_->setText(quesail::trText(QStringLiteral("请先关闭正在编辑该查询的标签页")));
                return QueryLibrary::Selection{};
            }
        }
        return selected;
    };
    struct WriteTarget {
        const quesail::ConnectionProfile *profile = nullptr;
        QueryScopeKey scope;
        QDir folder;
    };
    const auto resolveWriteTarget = [this, pane]() -> WriteTarget {
        auto findDbProfile = [this](const QString &pid) -> const quesail::ConnectionProfile * {
            if (pid.isEmpty()) return nullptr;
            const auto it = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &p) {
                return p.id == pid && !quesail::isNonDatabaseConnection(p.driver);
            });
            return it == profiles_.cend() ? nullptr : &*it;
        };
        if (!pane->isAllConnections()) {
            const auto *p = findDbProfile(pane->profileId);
            return {p, {pane->profileId, pane->database, pane->schema}, pane->folder};
        }
        const quesail::ConnectionProfile *p = nullptr;
        QString db, sc;
        const auto sel = pane->selection();
        if ((p = findDbProfile(sel.profileId)) != nullptr) {
            db = sel.database;
            sc = sel.schema;
        } else if ((p = findDbProfile(connection_->currentData().toString())) != nullptr) {
            db = (p->driver == DatabaseKind::SQLite) ? QString() : p->database;
        } else {
            for (const auto &candidate : std::as_const(profiles_)) {
                if (!quesail::isNonDatabaseConnection(candidate.driver)) {
                    p = &candidate;
                    db = (p->driver == DatabaseKind::SQLite) ? QString() : p->database;
                    break;
                }
            }
        }
        if (!p) return {};
        if (p->driver == DatabaseKind::SQLite) {
            db.clear();
            sc.clear();
        }
        QueryScopeKey scope{p->id, db, sc};
        return {p, scope, QDir(quesail::queryLibraryDirectory(dataDirectory_, scope.profileId, scope.database, scope.schema))};
    };
    const auto updateActions = [=] {
        const auto selected = pane->selection();
        const bool hasEntry = !selected.key.isEmpty();
        const bool snippet = selected.kind == QueryLibrary::EntryKind::Snippet;
        const bool singleConn = !pane->isAllConnections();
        const bool hasDbProfile = std::any_of(profiles_.cbegin(), profiles_.cend(), [](const auto &p) {
            return !quesail::isNonDatabaseConnection(p.driver);
        });
        open->setEnabled(hasEntry);
        create->setEnabled(singleConn || hasDbProfile);
        import->setEnabled(singleConn || hasDbProfile);
        createGroup->setEnabled(singleConn);
        rename->setEnabled(hasEntry && !snippet);
        move->setEnabled(hasEntry && pane->groups->count() > 2);
        remove->setEnabled(hasEntry);
        remove->setText(quesail::trText(snippet ? QStringLiteral("归档片段") : QStringLiteral("移到废纸篓")));
        remove->setIcon(quesail::ui::quickActionIcon(snippet ? Icon::Backup : Icon::Remove, false));
        const bool hasGroup = !pane->groups->currentData().toString().isEmpty();
        renameGroup->setEnabled(hasGroup);
        removeGroup->setEnabled(hasGroup);
    };

    connect(pane->grid->selectionModel(), &QItemSelectionModel::currentChanged, pane, updateActions);
    connect(open, &QToolButton::clicked, pane, openSelected);
    connect(pane->grid, &QTableView::doubleClicked, pane, [pane, openSelected](const QModelIndex &index) {
        if (index.column() == QueryLibrary::previewColumn) return;
        pane->grid->afterDoubleClick(index, [openSelected](const QModelIndex &) { openSelected(); });
    });
    connect(create, &QToolButton::clicked, pane, [this, pane, storePath, resolveWriteTarget] {
        const auto target = resolveWriteTarget();
        if (target.scope.profileId.isEmpty())
            return;
        auto metadata = target.profile ? metadata_->snapshot(*target.profile, target.scope.database, target.scope.schema)
                                       : quesail::MetadataSnapshotPtr{};
        createLibraryQuery(*pane, preferences_, target.profile, target.scope, target.folder,
                           std::move(metadata), storePath);
    });
    connect(createSnippet, &QToolButton::clicked, pane, [this, pane] {
        snippets_->edit(pane->profileId, pane->database, pane->groups->currentData().toString());
    });
    connect(createGroup, &QToolButton::clicked, pane, [this, pane] {
        if (pane->isAllConnections())
            return;
        const auto group = snippets_->createGroup(pane->profileId, pane->database, pane->groups->currentData().toString());
        if (!group.isEmpty()) pane->groups->setCurrentIndex(pane->groups->findData(group));
    });
    connect(renameGroup, &QToolButton::clicked, pane, [this, pane] {
        snippets_->renameGroup(pane->groups->currentData().toString());
    });
    connect(removeGroup, &QToolButton::clicked, pane, [this, pane] {
        snippets_->removeGroup(pane->groups->currentData().toString());
    });
    connect(archived, &QToolButton::clicked, pane, [this, pane] {
        snippets_->archived(pane->profileId, pane->database);
    });

    const auto refresh = [pane, updateActions] {
        pane->refresh();
        updateActions();
    };
    const auto formatTabTitle = [this, pane] {
        if (pane->isAllConnections())
            return quesail::trText(QStringLiteral("查询库")) + QStringLiteral(" · ") +
                   quesail::trText(QStringLiteral("全部连接"));
        QStringList scope{connection_->itemText(connection_->findData(pane->profileId))};
        if (!pane->database.isEmpty()) scope << pane->database;
        if (!pane->schema.isEmpty() && pane->schema != pane->database) scope << pane->schema;
        return quesail::trText(QStringLiteral("查询库")) + QStringLiteral(" · ") + scope.join(" / ");
    };
    connect(pane->connections, QOverload<int>::of(&QComboBox::currentIndexChanged), pane,
            [this, pane, tools, createSnippet, archived, refresh, formatTabTitle](int idx) {
                const QString nextPid = pane->connections->itemData(idx).toString();
                pane->profileId = nextPid;
                pane->database.clear();
                pane->schema.clear();
                pane->scanAllScopesForConnection = true;
                if (nextPid.isEmpty()) {
                    pane->folder = QDir(QDir(dataDirectory_).filePath(QStringLiteral("queries")));
                    pane->canUseSnippets = true;
                } else {
                    const auto it = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                                 [&](const auto &p) { return p.id == nextPid; });
                    if (it != profiles_.cend() && it->driver != DatabaseKind::SQLite)
                        pane->database = it->database;
                    pane->folder = QDir(quesail::queryLibraryDirectory(dataDirectory_, pane->profileId, pane->database, pane->schema));
                    pane->canUseSnippets = (it != profiles_.cend() && quesail::isMySqlFamily(it->driver));
                }
                {
                    const QSignalBlocker b(pane->types);
                    const int prevType = pane->types->currentData().toInt();
                    pane->types->clear();
                    pane->types->addItem(quesail::trText(QStringLiteral("全部类型")), static_cast<int>(QueryLibrary::EntryKind::All));
                    pane->types->addItem(quesail::trText(QStringLiteral("SQL 文件")), static_cast<int>(QueryLibrary::EntryKind::File));
                    if (pane->canUseSnippets)
                        pane->types->addItem(quesail::trText(QStringLiteral("查询片段")), static_cast<int>(QueryLibrary::EntryKind::Snippet));
                    pane->types->setCurrentIndex(qMax(0, pane->types->findData(prevType)));
                    pane->types->setVisible(pane->canUseSnippets);
                }
                for (auto *snippetAction : {createSnippet, archived})
                    tools->setButtonExcluded(snippetAction, !pane->canUseSnippets || pane->isAllConnections());
                pane->filter->setPlaceholderText(pane->canUseSnippets
                                                     ? quesail::trText(QStringLiteral("搜索查询名称或片段描述"))
                                                     : quesail::trText(QStringLiteral("搜索查询名称")));
                pane->refreshGroups();
                refresh();
                const int tabIdx = tabs_->indexOf(pane);
                if (tabIdx >= 0)
                    tabs_->setTabText(tabIdx, formatTabTitle());
            });
    connect(pane->filter, &QLineEdit::textChanged, pane, refresh);
    connect(pane->groups, QOverload<int>::of(&QComboBox::currentIndexChanged), pane, refresh);
    connect(pane->types, QOverload<int>::of(&QComboBox::currentIndexChanged), pane, refresh);
    connect(snippets_, &QuerySnippetController::libraryChanged, pane, [pane, refresh] {
        pane->refreshGroups();
        refresh();
    });
    connect(move, &QToolButton::clicked, pane, [this, pane, storePath] {
        const auto selected = pane->selection();
        if (selected.key.isEmpty()) return;
        const auto target = selectedGroup(*pane, *pane);
        if (target.isNull()) return;
        try {
            quesail::updateQuerySnippets(storePath, [&](auto &library) {
                if (selected.kind == QueryLibrary::EntryKind::Snippet) {
                    const auto item = std::find_if(library.snippets.begin(), library.snippets.end(),
                                                   [&](const auto &entry) { return entry.id == selected.key && !entry.archived; });
                    if (item == library.snippets.end()) throw std::runtime_error("查询片段已不可用");
                    item->groupId = target;
                } else {
                    const QueryScopeKey rowScope{selected.profileId, selected.database, selected.schema};
                    const QString path = !selected.absPath.isEmpty() ? selected.absPath
                                                                     : pane->folder.filePath(selected.key);
                    const QFileInfo file(path);
                    if (!file.isFile() || file.isSymLink()) throw std::runtime_error("查询文件已不可用");
                    pane->assignFileGroup(selected.key, target, library, rowScope);
                }
            });
            snippets_->reload();
        } catch (const std::exception &e) {
            showError(quesail::trText(QStringLiteral("移动查询失败")), QString::fromUtf8(e.what()));
        }
    });
    connect(import, &QToolButton::clicked, pane, [this, pane, resolveWriteTarget] {
        const auto target = resolveWriteTarget();
        if (target.scope.profileId.isEmpty())
            return;
        const auto path = QFileDialog::getOpenFileName(
            this, quesail::trText(QStringLiteral("导入 SQL 到查询库")),
            quesail::ui::defaultOpenDirectory(this),
            quesail::trText(QStringLiteral("SQL 文件 (*.sql)")));
        if (path.isEmpty()) return;
        const auto name = askQueryName(this, QFileInfo(path).completeBaseName());
        if (name.isEmpty()) return;
        try {
            const auto document = quesail::readScriptDocument(path);
            QDir dir = target.folder;
            if (!dir.mkpath(".")) throw std::runtime_error("无法创建查询库目录");
            const auto targetPath = dir.filePath(name);
            if (QFileInfo::exists(targetPath)) throw std::runtime_error("查询库中已有同名文件");
            quesail::writeScriptDocument(document, targetPath, document.text, false);
            navigation_->refreshQueryLibraryTree();
            pane->showFile(name, target.scope, dir);
        } catch (const std::exception &e) {
            showError(quesail::trText(QStringLiteral("导入查询失败")), QString::fromUtf8(e.what()));
        }
    });
    connect(rename, &QToolButton::clicked, pane, [this, pane, editableSelection, storePath] {
        const auto sel = editableSelection();
        const auto old = sel.key;
        if (old.isEmpty()) return;
        const auto name = askQueryName(this, QFileInfo(old).completeBaseName());
        if (name.isEmpty() || name == old) return;
        const QueryScopeKey rowScope{sel.profileId, sel.database, sel.schema};
        QDir rowDir(quesail::queryLibraryDirectory(dataDirectory_, rowScope.profileId, rowScope.database, rowScope.schema));
        if (!rowDir.rename(old, name)) {
            showError(quesail::trText(QStringLiteral("重命名失败")),
                      quesail::trText(QStringLiteral("同名查询已存在或查询库不可写。")));
            return;
        }
        try {
            if (std::any_of(snippets_->library().files.cbegin(), snippets_->library().files.cend(),
                            [&](const auto &file) {
                                return QueryLibrary::scopedTo(file, rowScope) &&
                                       (file.fileName == old || file.fileName == name);
                            })) {
                quesail::updateQuerySnippets(storePath, [&](auto &library) {
                    library.files.erase(std::remove_if(library.files.begin(), library.files.end(),
                                                       [&](const auto &file) {
                                                           return QueryLibrary::scopedTo(file, rowScope) &&
                                                                  file.fileName == name;
                                                       }),
                                        library.files.end());
                    for (auto &file : library.files) {
                        if (QueryLibrary::scopedTo(file, rowScope) && file.fileName == old)
                            file.fileName = name;
                    }
                });
            }
        } catch (const std::exception &e) {
            const bool restored = rowDir.rename(name, old);
            showError(quesail::trText(QStringLiteral("重命名失败")),
                      QString::fromUtf8(e.what()) +
                          (restored ? QString{} : quesail::trText(QString("\n文件现名为 %1，请在查询库中重新设置分组。")).arg(name)));
            pane->refresh();
            return;
        }
        try {
            snippets_->reload();
        } catch (const std::exception &e) {
            showError(quesail::trText(QStringLiteral("刷新查询库失败")), QString::fromUtf8(e.what()));
        }
        pane->refresh();
    });
    connect(remove, &QToolButton::clicked, pane, [this, pane, editableSelection, storePath] {
        const auto selected = pane->selection();
        if (selected.key.isEmpty()) return;
        if (selected.kind == QueryLibrary::EntryKind::Snippet) {
            snippets_->archive(selected.key, true);
            return;
        }
        const auto sel = editableSelection();
        const auto name = sel.key;
        if (name.isEmpty()) return;
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
        if (quesail::ui::MessageDialog::question(
                this, quesail::trText(QStringLiteral("移除查询")),
                quesail::trText(QString("将 %1 移到废纸篓？")).arg(name),
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
            return;
        const QueryScopeKey rowScope{sel.profileId, sel.database, sel.schema};
        QDir rowDir(quesail::queryLibraryDirectory(dataDirectory_, rowScope.profileId, rowScope.database, rowScope.schema));
        const auto original = rowDir.filePath(name);
        QString trashedPath;
        if (!QFile::moveToTrash(original, &trashedPath)) {
            showError(quesail::trText(QStringLiteral("移除失败")),
                      quesail::trText(QStringLiteral("无法把查询文件移到废纸篓。")));
            return;
        }
        try {
            if (std::any_of(snippets_->library().files.cbegin(), snippets_->library().files.cend(),
                            [&](const auto &entry) {
                                return QueryLibrary::scopedTo(entry, rowScope) && entry.fileName == name;
                            })) {
                quesail::updateQuerySnippets(storePath, [&](auto &library) {
                    pane->assignFileGroup(name, {}, library, rowScope);
                });
                snippets_->reload();
            }
        } catch (const std::exception &e) {
            const bool restored = !trashedPath.isEmpty() && QFile::rename(trashedPath, original);
            showError(quesail::trText(QStringLiteral("清理查询分组失败")),
                      QString::fromUtf8(e.what()) +
                          (restored ? QString{} : quesail::trText(QStringLiteral("\n查询文件已移到废纸篓。"))));
        }
#endif
        navigation_->refreshQueryLibraryTree();
        pane->refresh();
    });

    refresh();
    tabs_->setCurrentIndex(addWorkspaceTab(pane, formatTabTitle(), quesail::ui::objectIcon("querySnippets")));
}

void MainWindow::saveQueryInLibrary(QueryPane *query) {
    if (!query || query->kind != quesail::WorkspaceTabKind::Query || query->profileId.isEmpty()) {
        status_->setText(quesail::trText(QStringLiteral("请先打开带数据库连接的查询编辑器")));
        return;
    }
    if (!query->scriptReady() || query->editor->largeDocument()) {
        status_->setText(quesail::trText(QStringLiteral("请使用保存 SQL 将大文件写入磁盘")));
        return;
    }
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                      [query](const auto &p) { return p.id == query->profileId; });
    const bool sqlite = profile != profiles_.cend() && profile->driver == DatabaseKind::SQLite;
    const auto database = sqlite ? QString{} : query->database;
    const auto schema = sqlite ? QString{} : query->schema;
    const QDir folder(quesail::queryLibraryDirectory(dataDirectory_, query->profileId, database, schema));
    const auto name = askQueryName(this, QFileInfo(query->script.path).completeBaseName());
    if (name.isEmpty()) return;
    try {
        if (!folder.mkpath(".")) throw std::runtime_error("无法创建查询库目录");
        const auto path = folder.filePath(name);
        notifyQueryPaneBeforeSave(query, path);
        const auto document = quesail::writeScriptDocument(query->script, path, query->editor->toPlainText(), false);
        query->script = document;
        notifyQueryPaneAfterSave(query, path);
        query->editor->document()->setModified(false);
        emit query->documentChanged();
        for (int i = 0; i < tabs_->count(); ++i) {
            if (auto *library = dynamic_cast<QueryLibrary *>(tabs_->widget(i));
                library && (library->isAllConnections() ||
                            (library->profileId == query->profileId &&
                             (library->scanAllScopesForConnection ||
                              (library->database == database && library->schema == schema))))) {
                library->refresh();
            }
        }
        navigation_->refreshQueryLibraryTree();
        status_->setText(quesail::trText(QStringLiteral("已保存到查询库")));
    } catch (const std::exception &e) {
        showError(quesail::trText(QStringLiteral("保存到查询库失败")), QString::fromUtf8(e.what()));
    }
}
