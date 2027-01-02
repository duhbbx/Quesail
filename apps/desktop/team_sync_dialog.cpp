#include "team_sync_dialog.hpp"
#include "background_job.hpp"
#include "quesail/i18n.hpp"
#include "quesail/project_scope.hpp"
#include <QScopeGuard>
#include "components.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"

#include <QAbstractTableModel>
#include <QApplication>
#include <QClipboard>
#include <QColor>
#include <QDateTime>
#include <QFile>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QSaveFile>
#include <QSplitter>
#include <QTabWidget>
#include <QTableView>
#include <QThread>
#include <QVBoxLayout>
#include <memory>
#include <utility>

namespace {

constexpr qint64 kMaxTeamBundleBytes = 16 * 1024 * 1024;

QString diffCategoryLabel(const QString &category) {
    if (category == QLatin1String("connection"))
        return QStringLiteral("连接");
    if (category == QLatin1String("snippet"))
        return QStringLiteral("SQL 片段");
    if (category == QLatin1String("maskedColumnPattern"))
        return QStringLiteral("脱敏列规则");
    return category;
}

QString diffKindLabel(quesail::TeamDiffKind kind) {
    static constexpr struct { quesail::TeamDiffKind kind; const char *label; } kTable[] = {
        {quesail::TeamDiffKind::OnlyLocal, "仅本地"},
        {quesail::TeamDiffKind::OnlyRemote, "仅远程"},
        {quesail::TeamDiffKind::Modified, "已变更"},
        {quesail::TeamDiffKind::Identical, "一致"},
    };
    for (int i = 0; i < int(sizeof(kTable) / sizeof(kTable[0])); ++i) {
        if (kTable[i].kind == kind)
            return QString::fromUtf8(kTable[i].label);
    }
    return {};
}

} // namespace

class TeamSyncDialog::ExportConnectionModel final : public QAbstractTableModel {
public:
    explicit ExportConnectionModel(const QVector<quesail::TeamConnectionSpec> *items, QObject *parent = nullptr)
        : QAbstractTableModel(parent), items_(items) {
        checked_.fill(true, items_ ? items_->size() : 0);
    }

    void setAllChecked(bool checked) {
        if (checked_.isEmpty())
            return;
        checked_.fill(checked);
        emit dataChanged(index(0, 0), index(rowCount() - 1, 0), {Qt::CheckStateRole});
    }

    void resetChecks() {
        beginResetModel();
        checked_.fill(true, items_ ? items_->size() : 0);
        endResetModel();
    }

    bool isChecked(int row) const {
        return row >= 0 && row < checked_.size() && checked_.at(row);
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return (parent.isValid() || !items_) ? 0 : items_->size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 4;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0:
            return quesail::trText(QStringLiteral("导出"));
        case 1:
            return quesail::trText(QStringLiteral("连接名称"));
        case 2:
            return quesail::trText(QStringLiteral("驱动 / 环境"));
        case 3:
            return quesail::trText(QStringLiteral("目标地址"));
        default:
            return {};
        }
    }

    Qt::ItemFlags flags(const QModelIndex &index) const override {
        if (!index.isValid())
            return Qt::NoItemFlags;
        auto base = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if (index.column() == 0)
            base |= Qt::ItemIsUserCheckable;
        return base;
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        if (!items_ || !index.isValid() || index.row() < 0 || index.row() >= items_->size())
            return {};
        const auto &c = items_->at(index.row());

        if (index.column() == 0) {
            if (role == Qt::CheckStateRole)
                return checked_.at(index.row()) ? Qt::Checked : Qt::Unchecked;
            return {};
        }
        if (role == Qt::DecorationRole && index.column() == 1)
            return quesail::ui::connectionListIcon(c.driver);
        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case 1:
                return c.name.isEmpty() ? c.id : c.name;
            case 2:
                return QStringLiteral("%1 · %2")
                    .arg(quesail::databaseKindName(c.driver),
                         quesail::connectionEnvironmentLabel(c.environment));
            case 3:
                return c.host.isEmpty() ? c.database : QStringLiteral("%1:%2/%3").arg(c.host).arg(c.port).arg(c.database);
            default:
                return {};
            }
        }
        return {};
    }

    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override {
        if (!index.isValid() || index.column() != 0 || role != Qt::CheckStateRole)
            return false;
        const int row = index.row();
        if (row < 0 || row >= checked_.size())
            return false;
        const bool next = (value.toInt() == Qt::Checked);
        if (checked_[row] == next)
            return false;
        checked_[row] = next;
        emit dataChanged(index, index, {Qt::CheckStateRole});
        return true;
    }

private:
    const QVector<quesail::TeamConnectionSpec> *items_ = nullptr;
    QVector<bool> checked_;
};

class TeamSyncDialog::ExportSnippetModel final : public QAbstractTableModel {
public:
    explicit ExportSnippetModel(const QVector<quesail::TeamSnippetSpec> *items, QObject *parent = nullptr)
        : QAbstractTableModel(parent), items_(items) {
        checked_.fill(true, items_ ? items_->size() : 0);
    }

    void setAllChecked(bool checked) {
        if (checked_.isEmpty())
            return;
        checked_.fill(checked);
        emit dataChanged(index(0, 0), index(rowCount() - 1, 0), {Qt::CheckStateRole});
    }

    void resetChecks() {
        beginResetModel();
        checked_.fill(true, items_ ? items_->size() : 0);
        endResetModel();
    }

    bool isChecked(int row) const {
        return row >= 0 && row < checked_.size() && checked_.at(row);
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return (parent.isValid() || !items_) ? 0 : items_->size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 4;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0:
            return quesail::trText(QStringLiteral("导出"));
        case 1:
            return quesail::trText(QStringLiteral("片段名称"));
        case 2:
            return quesail::trText(QStringLiteral("方言"));
        case 3:
            return quesail::trText(QStringLiteral("分类"));
        default:
            return {};
        }
    }

    Qt::ItemFlags flags(const QModelIndex &index) const override {
        if (!index.isValid())
            return Qt::NoItemFlags;
        auto base = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if (index.column() == 0)
            base |= Qt::ItemIsUserCheckable;
        return base;
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        if (!items_ || !index.isValid() || index.row() < 0 || index.row() >= items_->size())
            return {};
        const auto &s = items_->at(index.row());
        if (index.column() == 0) {
            if (role == Qt::CheckStateRole)
                return checked_.at(index.row()) ? Qt::Checked : Qt::Unchecked;
            return {};
        }
        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case 1:
                return s.name.isEmpty() ? s.id : s.name;
            case 2:
                return s.dialectKey;
            case 3:
                return s.category;
            default:
                return {};
            }
        }
        return {};
    }

    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override {
        if (!index.isValid() || index.column() != 0 || role != Qt::CheckStateRole)
            return false;
        const int row = index.row();
        if (row < 0 || row >= checked_.size())
            return false;
        const bool next = (value.toInt() == Qt::Checked);
        if (checked_[row] == next)
            return false;
        checked_[row] = next;
        emit dataChanged(index, index, {Qt::CheckStateRole});
        return true;
    }

private:
    const QVector<quesail::TeamSnippetSpec> *items_ = nullptr;
    QVector<bool> checked_;
};

class TeamSyncDialog::DiffTableModel final : public QAbstractTableModel {
public:
    explicit DiffTableModel(const QVector<quesail::TeamDiffItem> *diffs, QObject *parent = nullptr)
        : QAbstractTableModel(parent), diffs_(diffs) {}

    void resetAll() {
        beginResetModel();
        endResetModel();
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return (parent.isValid() || !diffs_) ? 0 : diffs_->size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 5;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0:
            return quesail::trText(QStringLiteral("类别"));
        case 1:
            return quesail::trText(QStringLiteral("配置项"));
        case 2:
            return quesail::trText(QStringLiteral("差异状态"));
        case 3:
            return quesail::trText(QStringLiteral("本地摘要"));
        case 4:
            return quesail::trText(QStringLiteral("远程摘要"));
        default:
            return {};
        }
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        if (!diffs_ || !index.isValid() || index.row() < 0 || index.row() >= diffs_->size())
            return {};
        const auto &d = diffs_->at(index.row());
        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case 0:
                return diffCategoryLabel(d.category);
            case 1:
                return d.label;
            case 2:
                return diffKindLabel(d.kind);
            case 3:
                return d.localSummary;
            case 4:
                return d.remoteSummary;
            default:
                return {};
            }
        }
        if (role == Qt::ForegroundRole && index.column() == 2) {
            const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
            if (d.kind == quesail::TeamDiffKind::OnlyRemote) return QColor(p.success);
            if (d.kind == quesail::TeamDiffKind::Modified) return QColor(p.warning);
            if (d.kind == quesail::TeamDiffKind::OnlyLocal) return QColor(p.accent);
            return QColor(p.textMuted);
        }
        return {};
    }

private:
    const QVector<quesail::TeamDiffItem> *diffs_ = nullptr;
};

class TeamSyncDialog::MergedConnectionModel final : public QAbstractTableModel {
public:
    explicit MergedConnectionModel(const quesail::TeamWorkspaceBundle *bundle, QObject *parent = nullptr)
        : QAbstractTableModel(parent), bundle_(bundle) {}

    void resetAll() {
        beginResetModel();
        endResetModel();
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return (parent.isValid() || !bundle_) ? 0 : bundle_->connections.size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 4;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0:
            return quesail::trText(QStringLiteral("连接名称"));
        case 1:
            return quesail::trText(QStringLiteral("驱动"));
        case 2:
            return quesail::trText(QStringLiteral("主机与库"));
        case 3:
            return quesail::trText(QStringLiteral("环境 / 只读"));
        default:
            return {};
        }
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        if (!bundle_ || !index.isValid() || index.row() < 0 || index.row() >= bundle_->connections.size())
            return {};
        const auto &c = bundle_->connections.at(index.row());
        if (role == Qt::DecorationRole && index.column() == 0)
            return quesail::ui::connectionListIcon(c.driver);
        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case 0:
                return c.name.isEmpty() ? c.id : c.name;
            case 1:
                return quesail::databaseKindName(c.driver);
            case 2:
                return c.host.isEmpty()
                           ? c.database
                           : QStringLiteral("%1:%2/%3").arg(c.host).arg(c.port).arg(c.database);
            case 3:
                return QStringLiteral("%1%2")
                    .arg(quesail::connectionEnvironmentLabel(c.environment),
                         c.readOnly ? QStringLiteral(" · 只读") : QString());
            default:
                return {};
            }
        }
        return {};
    }

private:
    const quesail::TeamWorkspaceBundle *bundle_ = nullptr;
};

TeamSyncDialog::TeamSyncDialog(const QVector<quesail::ConnectionProfile> &localConnections,
                               const QVector<quesail::TeamSnippetSpec> &localSnippets,
                               QWidget *parent)
    : TeamSyncDialog(localConnections, localSnippets, {}, {}, parent) {}

TeamSyncDialog::TeamSyncDialog(const QVector<quesail::ConnectionProfile> &localConnections,
                               const QVector<quesail::TeamSnippetSpec> &localSnippets,
                               const QVector<quesail::ConnectionProject> &projects,
                               const QString &activeProjectId,
                               QWidget *parent)
    : QDialog(parent), localProfiles_(localConnections), projects_(projects),
      activeProjectId_(activeProjectId), localSnippets_(localSnippets) {
    setWindowTitle(QStringLiteral("团队配置同步"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    resize(960, 680);
    setMinimumSize(760, 540);

    allLocalConnections_ = quesail::buildTeamConnectionSpecsWithProjects(localProfiles_, projects_);
    QVector<quesail::TeamConnectionSpec> filteredAll;
    filteredAll.reserve(allLocalConnections_.size());
    for (const auto &spec : std::as_const(allLocalConnections_)) {
        if (quesail::isCommandDatabase(spec.driver) || quesail::isNonDatabaseConnection(spec.driver))
            continue;
        filteredAll.append(spec);
    }
    allLocalConnections_ = std::move(filteredAll);
    localConnections_ = allLocalConnections_;

    auto *rootLayout = new QVBoxLayout(this);
    rootLayout->setContentsMargins(14, 12, 14, 12);
    rootLayout->setSpacing(10);

    // Header
    auto *headerCard = new QFrame(this);
    quesail::ui::styleCardPanel(headerCard);
    auto *headerLayout = new QHBoxLayout(headerCard);
    headerLayout->setContentsMargins(12, 10, 12, 10);
    headerLayout->setSpacing(10);

    auto *title = new QLabel(QStringLiteral("团队工作区配置同步"), headerCard);
    title->setObjectName(QStringLiteral("sectionTitle"));
    auto *safetyBadge = quesail::ui::makeBadgeLabel(
        QStringLiteral("零凭据导出 · 不含任何密码或私钥"), QStringLiteral("dev"), headerCard);
    auto *hint = new QLabel(QStringLiteral("导出确定性排序的 JSON 以便 Git 协作与 Code Review"), headerCard);
    hint->setObjectName(QStringLiteral("muted"));

    headerLayout->addWidget(title);
    headerLayout->addWidget(safetyBadge);
    headerLayout->addWidget(hint, 1);
    rootLayout->addWidget(headerCard);

    // Remote backend configuration card (credentials are ephemeral and never saved)
    auto *remoteCard = new QFrame(this);
    quesail::ui::styleCardPanel(remoteCard);
    auto *remoteCardLayout = new QVBoxLayout(remoteCard);
    remoteCardLayout->setContentsMargins(12, 8, 12, 8);
    remoteCardLayout->setSpacing(8);

    auto *backendRow = new QHBoxLayout();
    backendRow->setSpacing(8);
    backendSelect_ = new quesail::ui::Select(remoteCard);
    backendSelect_->setObjectName(QStringLiteral("teamSyncBackendSelect"));
    backendSelect_->addItem(QStringLiteral("本地文件"),
                            static_cast<int>(quesail::TeamSyncBackend::LocalFile));
    backendSelect_->addItem(QStringLiteral("WebDAV"),
                            static_cast<int>(quesail::TeamSyncBackend::WebDav));
    backendSelect_->addItem(QStringLiteral("S3 兼容对象存储"),
                            static_cast<int>(quesail::TeamSyncBackend::S3Compatible));

    auto *ephemeralHint = new QLabel(
        QStringLiteral("远程凭据仅用于当前会话，关闭窗口后立即清除，绝不写入本地配置或团队配置包"),
        remoteCard);
    ephemeralHint->setObjectName(QStringLiteral("muted"));
    ephemeralHint->setWordWrap(true);

    remoteStatusLabel_ = new QLabel(remoteCard);
    remoteStatusLabel_->setObjectName(QStringLiteral("muted"));
    remoteStatusLabel_->setVisible(false);

    cancelRemoteBtn_ = new quesail::ui::Button(QStringLiteral("取消同步"),
                                               QStringLiteral("cancelTeamSyncRemote"),
                                               remoteCard);
    cancelRemoteBtn_->setVisible(false);

    backendRow->addWidget(new QLabel(QStringLiteral("同步方式"), remoteCard));
    backendRow->addWidget(backendSelect_);
    backendRow->addWidget(ephemeralHint, 1);
    backendRow->addWidget(remoteStatusLabel_);
    backendRow->addWidget(cancelRemoteBtn_);
    remoteCardLayout->addLayout(backendRow);

    remoteFieldsWidget_ = new QWidget(remoteCard);
    auto *remoteGrid = new QGridLayout(remoteFieldsWidget_);
    remoteGrid->setContentsMargins(0, 0, 0, 0);
    remoteGrid->setHorizontalSpacing(8);
    remoteGrid->setVerticalSpacing(6);

    endpointInput_ = new quesail::ui::TextInput(remoteFieldsWidget_);
    endpointInput_->setObjectName(QStringLiteral("teamSyncEndpointInput"));
    endpointInput_->setPlaceholderText(QStringLiteral("https://dav.example.com/quesail/team.json 或 https://s3.example.com"));

    bucketLabel_ = new QLabel(QStringLiteral("Bucket"), remoteFieldsWidget_);
    bucketInput_ = new quesail::ui::TextInput(remoteFieldsWidget_);
    bucketInput_->setObjectName(QStringLiteral("teamSyncBucketInput"));
    bucketInput_->setPlaceholderText(QStringLiteral("team-sync-bucket"));

    objectKeyLabel_ = new QLabel(QStringLiteral("Object Key"), remoteFieldsWidget_);
    objectKeyInput_ = new quesail::ui::TextInput(remoteFieldsWidget_);
    objectKeyInput_->setObjectName(QStringLiteral("teamSyncObjectKeyInput"));
    objectKeyInput_->setPlaceholderText(QStringLiteral("quesail/team-workspace.json"));

    regionLabel_ = new QLabel(QStringLiteral("Region"), remoteFieldsWidget_);
    regionInput_ = new quesail::ui::TextInput(remoteFieldsWidget_);
    regionInput_->setObjectName(QStringLiteral("teamSyncRegionInput"));
    regionInput_->setText(QStringLiteral("us-east-1"));

    usernameLabel_ = new QLabel(QStringLiteral("用户名"), remoteFieldsWidget_);
    usernameInput_ = new quesail::ui::TextInput(remoteFieldsWidget_);
    usernameInput_->setObjectName(QStringLiteral("teamSyncUsernameInput"));
    usernameInput_->setPlaceholderText(QStringLiteral("可选"));

    secretPrimaryLabel_ = new QLabel(QStringLiteral("密码 / Token"), remoteFieldsWidget_);
    secretPrimaryInput_ = new quesail::ui::TextInput(remoteFieldsWidget_);
    secretPrimaryInput_->setObjectName(QStringLiteral("teamSyncSecretPrimaryInput"));
    secretPrimaryInput_->setEchoMode(QLineEdit::Password);
    secretPrimaryInput_->setPlaceholderText(QStringLiteral("仅当前会话使用"));

    secretSecondaryLabel_ = new QLabel(QStringLiteral("Secret Key"), remoteFieldsWidget_);
    secretSecondaryInput_ = new quesail::ui::TextInput(remoteFieldsWidget_);
    secretSecondaryInput_->setObjectName(QStringLiteral("teamSyncSecretSecondaryInput"));
    secretSecondaryInput_->setEchoMode(QLineEdit::Password);
    secretSecondaryInput_->setPlaceholderText(QStringLiteral("仅当前会话使用"));

    sessionTokenLabel_ = new QLabel(QStringLiteral("Session Token"), remoteFieldsWidget_);
    sessionTokenInput_ = new quesail::ui::TextInput(remoteFieldsWidget_);
    sessionTokenInput_->setObjectName(QStringLiteral("teamSyncSessionTokenInput"));
    sessionTokenInput_->setEchoMode(QLineEdit::Password);
    sessionTokenInput_->setPlaceholderText(QStringLiteral("可选，仅当前会话使用"));

    verifyTlsCheck_ = new quesail::ui::CheckBox(QStringLiteral("校验 HTTPS 证书"), remoteFieldsWidget_);
    verifyTlsCheck_->setObjectName(QStringLiteral("teamSyncVerifyTlsCheck"));
    verifyTlsCheck_->setChecked(true);

    remoteGrid->addWidget(new QLabel(QStringLiteral("Endpoint URL"), remoteFieldsWidget_), 0, 0);
    remoteGrid->addWidget(endpointInput_, 0, 1, 1, 3);
    remoteGrid->addWidget(bucketLabel_, 0, 4);
    remoteGrid->addWidget(bucketInput_, 0, 5);
    remoteGrid->addWidget(objectKeyLabel_, 0, 6);
    remoteGrid->addWidget(objectKeyInput_, 0, 7);
    remoteGrid->addWidget(regionLabel_, 0, 8);
    remoteGrid->addWidget(regionInput_, 0, 9);

    remoteGrid->addWidget(usernameLabel_, 1, 0);
    remoteGrid->addWidget(usernameInput_, 1, 1);
    remoteGrid->addWidget(secretPrimaryLabel_, 1, 2);
    remoteGrid->addWidget(secretPrimaryInput_, 1, 3);
    remoteGrid->addWidget(secretSecondaryLabel_, 1, 4);
    remoteGrid->addWidget(secretSecondaryInput_, 1, 5);
    remoteGrid->addWidget(sessionTokenLabel_, 1, 6);
    remoteGrid->addWidget(sessionTokenInput_, 1, 7);
    remoteGrid->addWidget(verifyTlsCheck_, 1, 8, 1, 2);
    remoteGrid->setColumnStretch(1, 2);
    remoteGrid->setColumnStretch(3, 2);
    remoteGrid->setColumnStretch(5, 2);
    remoteGrid->setColumnStretch(7, 2);

    remoteCardLayout->addWidget(remoteFieldsWidget_);
    rootLayout->addWidget(remoteCard);

    tabs_ = new QTabWidget(this);

    // Tab 1: Export team config
    auto *exportTab = new QWidget(tabs_);
    auto *exportLayout = new QVBoxLayout(exportTab);
    exportLayout->setContentsMargins(10, 10, 10, 10);
    exportLayout->setSpacing(8);

    auto *metaRow = new QHBoxLayout();
    metaRow->setSpacing(8);
    workspaceNameInput_ = new quesail::ui::TextInput(exportTab);
    workspaceNameInput_->setText(QStringLiteral("Quesail Team Workspace"));
    workspaceNameInput_->setPlaceholderText(QStringLiteral("工作区名称"));

    maskedPatternsInput_ = new quesail::ui::TextInput(exportTab);
    maskedPatternsInput_->setPlaceholderText(QStringLiteral("脱敏列模式，逗号分隔（例如 password,secret,phone）"));

    metaRow->addWidget(new QLabel(QStringLiteral("工作区名称"), exportTab));
    metaRow->addWidget(workspaceNameInput_, 1);

    exportProjectFilter_ = new quesail::ui::Select(exportTab);
    exportProjectFilter_->setObjectName(QStringLiteral("teamSyncExportProjectFilter"));
    exportProjectFilter_->addItem(quesail::trText(QStringLiteral("全部项目")), QString{});
    exportProjectFilter_->addItem(quesail::trText(QStringLiteral("仅全局连接")), QStringLiteral("__global__"));
    for (int i = 0; i < int(projects_.size()); ++i) {
        const auto &proj = projects_.at(i);
        exportProjectFilter_->addItem(
            quesail::trText(QStringLiteral("项目：%1")).arg(proj.name), proj.id);
    }
    if (!activeProjectId_.isEmpty()) {
        const int idx = exportProjectFilter_->findData(activeProjectId_);
        if (idx >= 0)
            exportProjectFilter_->setCurrentIndex(idx);
    }
    metaRow->addWidget(new QLabel(quesail::trText(QStringLiteral("导出范围")), exportTab));
    metaRow->addWidget(exportProjectFilter_);
    metaRow->addWidget(new QLabel(QStringLiteral("脱敏列规则"), exportTab));
    metaRow->addWidget(maskedPatternsInput_, 1);
    exportLayout->addLayout(metaRow);

    auto *exportSplitter = new QSplitter(Qt::Horizontal, exportTab);
    exportSplitter->setChildrenCollapsible(false);

    auto *leftSelection = new QWidget(exportSplitter);
    auto *leftSelLayout = new QVBoxLayout(leftSelection);
    leftSelLayout->setContentsMargins(0, 0, 0, 0);
    leftSelLayout->setSpacing(6);

    auto *connBar = new QHBoxLayout();
    connBar->addWidget(new QLabel(QStringLiteral("非敏感连接列表"), leftSelection));
    connBar->addStretch();
    selectAllConnsBtn_ = new quesail::ui::Button(QStringLiteral("全选连接"), QStringLiteral("selectAllSyncConns"), leftSelection);
    deselectAllConnsBtn_ = new quesail::ui::Button(QStringLiteral("取消全选"), QStringLiteral("deselectAllSyncConns"), leftSelection);
    connBar->addWidget(selectAllConnsBtn_);
    connBar->addWidget(deselectAllConnsBtn_);
    leftSelLayout->addLayout(connBar);

    exportConnModel_ = new ExportConnectionModel(&localConnections_, this);
    exportConnTable_ = new QTableView(leftSelection);
    exportConnTable_->setModel(exportConnModel_);
    exportConnTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    exportConnTable_->setAlternatingRowColors(true);
    exportConnTable_->verticalHeader()->setVisible(false);
    exportConnTable_->horizontalHeader()->setStretchLastSection(true);
    exportConnTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    leftSelLayout->addWidget(exportConnTable_, 1);

    auto *snipBar = new QHBoxLayout();
    snipBar->addWidget(new QLabel(QStringLiteral("SQL 片段列表"), leftSelection));
    snipBar->addStretch();
    selectAllSnipsBtn_ = new quesail::ui::Button(QStringLiteral("全选片段"), QStringLiteral("selectAllSyncSnips"), leftSelection);
    deselectAllSnipsBtn_ = new quesail::ui::Button(QStringLiteral("取消全选"), QStringLiteral("deselectAllSyncSnips"), leftSelection);
    snipBar->addWidget(selectAllSnipsBtn_);
    snipBar->addWidget(deselectAllSnipsBtn_);
    leftSelLayout->addLayout(snipBar);

    exportSnippetModel_ = new ExportSnippetModel(&localSnippets_, this);
    exportSnippetTable_ = new QTableView(leftSelection);
    exportSnippetTable_->setModel(exportSnippetModel_);
    exportSnippetTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    exportSnippetTable_->setAlternatingRowColors(true);
    exportSnippetTable_->verticalHeader()->setVisible(false);
    exportSnippetTable_->horizontalHeader()->setStretchLastSection(true);
    exportSnippetTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    leftSelLayout->addWidget(exportSnippetTable_, 1);

    auto *rightPreview = new QWidget(exportSplitter);
    auto *rightPreviewLayout = new QVBoxLayout(rightPreview);
    rightPreviewLayout->setContentsMargins(0, 0, 0, 0);
    rightPreviewLayout->setSpacing(6);

    auto *previewBar = new QHBoxLayout();
    previewBar->addWidget(new QLabel(QStringLiteral("Git 友好确定性 JSON 预览"), rightPreview));
    previewBar->addStretch();
    copyJsonBtn_ = new quesail::ui::Button(QStringLiteral("复制 JSON"), QStringLiteral("copyTeamBundleJson"),
                                           quesail::ui::QuickActionIcon::Copy, rightPreview);
    saveJsonBtn_ = new quesail::ui::PushButton(QStringLiteral("保存到文件"), rightPreview);
    saveJsonBtn_->setProperty("primary", true);
    pushRemoteBtn_ = new quesail::ui::PushButton(QStringLiteral("推送到远程"), rightPreview);
    pushRemoteBtn_->setObjectName(QStringLiteral("pushTeamBundleRemoteBtn"));
    pushRemoteBtn_->setProperty("primary", true);
    previewBar->addWidget(copyJsonBtn_);
    previewBar->addWidget(saveJsonBtn_);
    previewBar->addWidget(pushRemoteBtn_);
    rightPreviewLayout->addLayout(previewBar);

    exportJsonPreview_ = new QPlainTextEdit(rightPreview);
    exportJsonPreview_->setReadOnly(true);
    exportJsonPreview_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    rightPreviewLayout->addWidget(exportJsonPreview_, 1);

    exportSplitter->addWidget(leftSelection);
    exportSplitter->addWidget(rightPreview);
    exportSplitter->setStretchFactor(0, 5);
    exportSplitter->setStretchFactor(1, 5);
    exportLayout->addWidget(exportSplitter, 1);

    tabs_->addTab(exportTab, QStringLiteral("导出团队配置"));

    // Tab 2: Import & merge
    auto *importTab = new QWidget(tabs_);
    auto *importLayout = new QVBoxLayout(importTab);
    importLayout->setContentsMargins(10, 10, 10, 10);
    importLayout->setSpacing(8);

    auto *importBar = new QHBoxLayout();
    importBar->setSpacing(8);
    openRemoteBtn_ = new quesail::ui::Button(QStringLiteral("选择团队配置文件"), QStringLiteral("openTeamBundleFile"),
                                             quesail::ui::QuickActionIcon::Open, importTab);
    pullRemoteBtn_ = new quesail::ui::PushButton(QStringLiteral("从远程拉取"), importTab);
    pullRemoteBtn_->setObjectName(QStringLiteral("pullTeamBundleRemoteBtn"));
    pullRemoteBtn_->setProperty("primary", true);
    remoteFileLabel_ = new QLabel(QStringLiteral("尚未加载团队配置文件"), importTab);
    remoteFileLabel_->setObjectName(QStringLiteral("muted"));

    strategySelect_ = new quesail::ui::Select(importTab);
    strategySelect_->addItem(QStringLiteral("保留本地配置 (KeepLocal)"),
                             static_cast<int>(quesail::TeamMergeStrategy::KeepLocal));
    strategySelect_->addItem(QStringLiteral("使用远程配置 (UseRemote)"),
                             static_cast<int>(quesail::TeamMergeStrategy::UseRemote));
    strategySelect_->addItem(QStringLiteral("保留双方配置 (KeepBoth)"),
                             static_cast<int>(quesail::TeamMergeStrategy::KeepBoth));

    diffSummaryBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("等待加载"), QStringLiteral("default"), importTab);

    importBar->addWidget(openRemoteBtn_);
    importBar->addWidget(pullRemoteBtn_);
    importBar->addWidget(remoteFileLabel_, 1);
    importBar->addWidget(new QLabel(QStringLiteral("冲突合并策略"), importTab));
    importBar->addWidget(strategySelect_);
    importTargetProjectSelect_ = new quesail::ui::Select(importTab);
    importTargetProjectSelect_->setObjectName(QStringLiteral("teamSyncImportTargetProject"));
    importTargetProjectSelect_->addItem(quesail::trText(QStringLiteral("保留原作用域")), QStringLiteral("preserve"));
    importTargetProjectSelect_->addItem(quesail::trText(QStringLiteral("导入为全局连接")), QStringLiteral("global"));
    for (int i = 0; i < int(projects_.size()); ++i) {
        const auto &proj = projects_.at(i);
        importTargetProjectSelect_->addItem(
            quesail::trText(QStringLiteral("导入到项目：%1")).arg(proj.name),
            QStringLiteral("project:") + proj.id);
    }
    importBar->addWidget(new QLabel(quesail::trText(QStringLiteral("导入目标")), importTab));
    importBar->addWidget(importTargetProjectSelect_);
    importBar->addWidget(diffSummaryBadge_);
    importLayout->addLayout(importBar);

    auto *mergeSplitter = new QSplitter(Qt::Vertical, importTab);
    mergeSplitter->setChildrenCollapsible(false);

    diffModel_ = new DiffTableModel(&diffs_, this);
    diffTable_ = new QTableView(mergeSplitter);
    diffTable_->setModel(diffModel_);
    diffTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    diffTable_->setAlternatingRowColors(true);
    diffTable_->verticalHeader()->setVisible(false);
    diffTable_->horizontalHeader()->setStretchLastSection(true);
    diffTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    diffTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);

    auto *mergedWrap = new QWidget(mergeSplitter);
    auto *mergedWrapLayout = new QVBoxLayout(mergedWrap);
    mergedWrapLayout->setContentsMargins(0, 4, 0, 0);
    mergedWrapLayout->setSpacing(6);

    mergedSummaryLabel_ = new QLabel(QStringLiteral("合并预览：尚未加载远程配置"), mergedWrap);
    mergedSummaryLabel_->setObjectName(QStringLiteral("sectionTitle"));
    mergedWrapLayout->addWidget(mergedSummaryLabel_);

    mergedConnModel_ = new MergedConnectionModel(&mergedBundle_, this);
    mergedConnTable_ = new QTableView(mergedWrap);
    mergedConnTable_->setModel(mergedConnModel_);
    mergedConnTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    mergedConnTable_->setAlternatingRowColors(true);
    mergedConnTable_->verticalHeader()->setVisible(false);
    mergedConnTable_->horizontalHeader()->setStretchLastSection(true);
    mergedWrapLayout->addWidget(mergedConnTable_, 1);

    mergeSplitter->addWidget(diffTable_);
    mergeSplitter->addWidget(mergedWrap);
    mergeSplitter->setStretchFactor(0, 5);
    mergeSplitter->setStretchFactor(1, 5);
    importLayout->addWidget(mergeSplitter, 1);

    auto *importFooter = new QHBoxLayout();
    importFooter->addStretch();
    auto *closeBtn = new quesail::ui::Button(QStringLiteral("关闭"), QStringLiteral("closeTeamSyncDialog"), importTab);
    applyMergeBtn_ = new quesail::ui::PushButton(QStringLiteral("应用合并"), importTab);
    applyMergeBtn_->setProperty("primary", true);
    applyMergeBtn_->setEnabled(false);
    importFooter->addWidget(closeBtn);
    importFooter->addWidget(applyMergeBtn_);
    importLayout->addLayout(importFooter);

    tabs_->addTab(importTab, QStringLiteral("导入并合并"));
    rootLayout->addWidget(tabs_, 1);

    // Signals
    connect(workspaceNameInput_, &QLineEdit::textChanged, this, &TeamSyncDialog::refreshExportPreview);
    connect(maskedPatternsInput_, &QLineEdit::textChanged, this, &TeamSyncDialog::refreshExportPreview);
    connect(exportConnModel_, &QAbstractItemModel::dataChanged, this, &TeamSyncDialog::refreshExportPreview);
    connect(exportProjectFilter_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { applyExportProjectFilter(); });
    connect(exportSnippetModel_, &QAbstractItemModel::dataChanged, this, &TeamSyncDialog::refreshExportPreview);
    connect(selectAllConnsBtn_, &QToolButton::clicked, this, [this] { selectAllExportConnections(true); });
    connect(deselectAllConnsBtn_, &QToolButton::clicked, this, [this] { selectAllExportConnections(false); });
    connect(selectAllSnipsBtn_, &QToolButton::clicked, this, [this] { selectAllExportSnippets(true); });
    connect(deselectAllSnipsBtn_, &QToolButton::clicked, this, [this] { selectAllExportSnippets(false); });
    connect(copyJsonBtn_, &QToolButton::clicked, this, &TeamSyncDialog::copyExportJson);
    connect(saveJsonBtn_, &QPushButton::clicked, this, &TeamSyncDialog::saveExportJsonFile);
    connect(pushRemoteBtn_, &QPushButton::clicked, this, &TeamSyncDialog::pushRemoteBundle);

    connect(backendSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &TeamSyncDialog::updateBackendUi);
    connect(cancelRemoteBtn_, &QToolButton::clicked, this, &TeamSyncDialog::cancelRemoteOperation);
    connect(openRemoteBtn_, &QToolButton::clicked, this, &TeamSyncDialog::openRemoteBundleFile);
    connect(pullRemoteBtn_, &QPushButton::clicked, this, &TeamSyncDialog::pullRemoteBundle);
    connect(strategySelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &TeamSyncDialog::recomputeDiffAndMerge);
    connect(applyMergeBtn_, &QPushButton::clicked, this, &TeamSyncDialog::applyMergeAndAccept);
    connect(closeBtn, &QToolButton::clicked, this, &QDialog::reject);
    connect(this, &QDialog::finished, this, [this](int) {
        if (remoteCancel_)
            remoteCancel_->store(true);
        scrubRemoteSecrets();
    });

    applyExportProjectFilter();
    mergedBundle_ = buildFullLocalBundle();
    refreshExportPreview();
    updateBackendUi();
}

TeamSyncDialog::~TeamSyncDialog() {
    if (remoteCancel_)
        remoteCancel_->store(true);
    scrubRemoteSecrets();
}

quesail::TeamWorkspaceBundle TeamSyncDialog::mergedBundle() const {
    return mergedBundle_;
}

QString TeamSyncDialog::importTargetMode() const {
    if (!importTargetProjectSelect_)
        return QStringLiteral("preserve");
    const QString data = importTargetProjectSelect_->currentData().toString();
    if (data.startsWith(QLatin1String("project:")))
        return QStringLiteral("project");
    return data.isEmpty() ? QStringLiteral("preserve") : data;
}

QString TeamSyncDialog::importTargetProjectId() const {
    if (!importTargetProjectSelect_)
        return {};
    const QString data = importTargetProjectSelect_->currentData().toString();
    return data.startsWith(QLatin1String("project:")) ? data.mid(8) : QString{};
}

void TeamSyncDialog::applyExportProjectFilter() {
    const QString key = exportProjectFilter_ ? exportProjectFilter_->currentData().toString() : QString{};
    if (key.isEmpty()) {
        localConnections_ = allLocalConnections_;
    } else {
        const bool globalOnly = (key == QLatin1String("__global__"));
        const QString projId = globalOnly ? QString{} : key;
        const auto filtered = quesail::buildTeamConnectionSpecsWithProjects(
            localProfiles_, projects_, projId, globalOnly);
        QVector<quesail::TeamConnectionSpec> out;
        out.reserve(filtered.size());
        for (int i = 0; i < int(filtered.size()); ++i) {
            const auto &spec = filtered.at(i);
            if (quesail::isCommandDatabase(spec.driver) || quesail::isNonDatabaseConnection(spec.driver))
                continue;
            out.append(spec);
        }
        localConnections_ = std::move(out);
    }
    if (exportConnModel_)
        exportConnModel_->resetChecks();
    refreshExportPreview();
}

quesail::TeamWorkspaceBundle TeamSyncDialog::buildLocalExportBundle(bool selectedOnly) const {
    quesail::TeamWorkspaceBundle bundle;
    bundle.formatVersion = 1;
    bundle.workspaceName = workspaceNameInput_->text().trimmed();
    if (exportProjectFilter_) {
        const QString key = exportProjectFilter_->currentData().toString();
        if (const auto *proj = quesail::findConnectionProject(projects_, key))
            bundle.projectName = proj->name;
    }
    bundle.exportedAtIso = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);

    for (int i = 0; i < localConnections_.size(); ++i) {
        if (!selectedOnly || exportConnModel_->isChecked(i))
            bundle.connections.append(localConnections_.at(i));
    }
    for (int i = 0; i < localSnippets_.size(); ++i) {
        if (!selectedOnly || exportSnippetModel_->isChecked(i))
            bundle.snippets.append(localSnippets_.at(i));
    }

    const QStringList pats = maskedPatternsInput_->text().split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (const QString &p : pats) {
        const QString trimmed = p.trimmed();
        if (!trimmed.isEmpty())
            bundle.maskedColumnPatterns.append(trimmed);
    }
    return bundle;
}

quesail::TeamWorkspaceBundle TeamSyncDialog::buildFullLocalBundle() const {
    return buildLocalExportBundle(false);
}

quesail::TeamMergeStrategy TeamSyncDialog::currentStrategy() const {
    return static_cast<quesail::TeamMergeStrategy>(strategySelect_->currentData().toInt());
}

void TeamSyncDialog::refreshExportPreview() {
    const auto bundle = buildLocalExportBundle(true);
    const QByteArray jsonBytes = quesail::exportTeamBundleJson(bundle);
    exportJsonPreview_->setPlainText(QString::fromUtf8(jsonBytes));
}

void TeamSyncDialog::selectAllExportConnections(bool checked) {
    exportConnModel_->setAllChecked(checked);
    refreshExportPreview();
}

void TeamSyncDialog::selectAllExportSnippets(bool checked) {
    exportSnippetModel_->setAllChecked(checked);
    refreshExportPreview();
}

void TeamSyncDialog::copyExportJson() {
    QApplication::clipboard()->setText(exportJsonPreview_->toPlainText());
}

void TeamSyncDialog::saveExportJsonFile() {
    const auto bundle = buildLocalExportBundle(true);
    const QByteArray jsonBytes = quesail::exportTeamBundleJson(bundle);
    QString violation;
    if (!quesail::verifyBundleContainsNoSecrets(jsonBytes, &violation)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("安全校验未通过"), violation);
        return;
    }

    const QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("保存团队配置包"),
        quesail::ui::defaultSaveFilePath(this, QStringLiteral("quesail-team-workspace.json")),
        QStringLiteral("JSON 文件 (*.json)"));
    if (path.isEmpty())
        return;

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("保存失败"), file.errorString());
        return;
    }
    if (file.write(jsonBytes) != jsonBytes.size() || !file.commit()) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("保存失败"), file.errorString());
        return;
    }
    quesail::ui::MessageDialog::information(
        this, QStringLiteral("导出成功"),
        quesail::trText(QStringLiteral("已将 %1 个连接与 %2 个 SQL 片段（零凭据）保存到：\n%3"))
            .arg(bundle.connections.size())
            .arg(bundle.snippets.size())
            .arg(path));
}

void TeamSyncDialog::openRemoteBundleFile() {
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("选择团队配置文件"), quesail::ui::defaultOpenDirectory(this),
        QStringLiteral("JSON 文件 (*.json);;所有文件 (*)"));
    if (path.isEmpty())
        return;

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("读取失败"), file.errorString());
        return;
    }
    if (file.size() > kMaxTeamBundleBytes) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("读取失败"),
                                            QStringLiteral("团队配置文件超过 16 MB 上限。"));
        return;
    }

    QString err;
    const QByteArray bytes = file.readAll();
    const quesail::TeamWorkspaceBundle parsed = quesail::importTeamBundleJson(bytes, &err);
    if (!err.isEmpty()) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("团队配置导入被拒绝"), err);
        return;
    }

    remoteBundle_ = parsed;
    hasRemoteBundle_ = true;
    remoteFileLabel_->setText(path);
    applyMergeBtn_->setEnabled(true);
    recomputeDiffAndMerge();
}

void TeamSyncDialog::recomputeDiffAndMerge() {
    if (!hasRemoteBundle_)
        return;

    const auto local = buildFullLocalBundle();
    diffs_ = quesail::diffTeamBundles(local, remoteBundle_);
    diffModel_->resetAll();

    int onlyLocal = 0;
    int onlyRemote = 0;
    int modified = 0;
    for (const auto &d : diffs_) {
        if (d.kind == quesail::TeamDiffKind::OnlyLocal)
            ++onlyLocal;
        else if (d.kind == quesail::TeamDiffKind::OnlyRemote)
            ++onlyRemote;
        else if (d.kind == quesail::TeamDiffKind::Modified)
            ++modified;
    }
    diffSummaryBadge_->setText(
        quesail::trText(QStringLiteral("新增 %1 · 变更 %2 · 仅本地 %3")).arg(onlyRemote).arg(modified).arg(onlyLocal));

    mergedBundle_ = quesail::mergeTeamBundles(local, remoteBundle_, currentStrategy());
    mergedConnModel_->resetAll();
    mergedSummaryLabel_->setText(
        quesail::trText(QStringLiteral("合并预览：共 %1 个连接、%2 个 SQL 片段、%3 条脱敏规则"))
            .arg(mergedBundle_.connections.size())
            .arg(mergedBundle_.snippets.size())
            .arg(mergedBundle_.maskedColumnPatterns.size()));
}

void TeamSyncDialog::applyMergeAndAccept() {
    if (!hasRemoteBundle_) {
        reject();
        return;
    }
    recomputeDiffAndMerge();
    accept();
}

quesail::TeamSyncBackend TeamSyncDialog::currentBackend() const {
    return static_cast<quesail::TeamSyncBackend>(backendSelect_->currentData().toInt());
}

quesail::TeamSyncRemoteConfig TeamSyncDialog::buildRemoteConfig() const {
    quesail::TeamSyncRemoteConfig cfg;
    cfg.backend = currentBackend();
    cfg.endpointUrl = endpointInput_->text().trimmed();
    cfg.bucket = bucketInput_->text().trimmed();
    cfg.objectKey = objectKeyInput_->text().trimmed();
    cfg.region = regionInput_->text().trimmed();
    if (cfg.region.isEmpty())
        cfg.region = QStringLiteral("us-east-1");
    cfg.username = usernameInput_->text().trimmed();
    cfg.verifyTls = verifyTlsCheck_->isChecked();
    return cfg;
}

quesail::TeamSyncCredentials TeamSyncDialog::buildRemoteCredentials() const {
    quesail::TeamSyncCredentials creds;
    creds.passwordOrAccessKey = secretPrimaryInput_->text();
    creds.secretAccessKey = secretSecondaryInput_->text();
    creds.sessionToken = sessionTokenInput_->text();
    return creds;
}

void TeamSyncDialog::updateBackendUi() {
    const auto backend = currentBackend();
    const bool isLocal = (backend == quesail::TeamSyncBackend::LocalFile);
    const bool isWebDav = (backend == quesail::TeamSyncBackend::WebDav);
    const bool isS3 = (backend == quesail::TeamSyncBackend::S3Compatible);

    remoteFieldsWidget_->setVisible(!isLocal);

    bucketLabel_->setVisible(isS3);
    bucketInput_->setVisible(isS3);
    regionLabel_->setVisible(isS3);
    regionInput_->setVisible(isS3);
    secretSecondaryLabel_->setVisible(isS3);
    secretSecondaryInput_->setVisible(isS3);
    sessionTokenLabel_->setVisible(isS3);
    sessionTokenInput_->setVisible(isS3);

    usernameLabel_->setVisible(isWebDav);
    usernameInput_->setVisible(isWebDav);

    objectKeyLabel_->setText(isWebDav ? QStringLiteral("子路径 / Key") : QStringLiteral("Object Key"));
    objectKeyInput_->setPlaceholderText(isWebDav ? QStringLiteral("可选，例如 team.json")
                                                 : QStringLiteral("quesail/team-workspace.json"));
    secretPrimaryLabel_->setText(isS3 ? QStringLiteral("Access Key") : QStringLiteral("密码 / Token"));

    openRemoteBtn_->setVisible(isLocal);
    pullRemoteBtn_->setVisible(!isLocal);
    pushRemoteBtn_->setVisible(!isLocal);
}

void TeamSyncDialog::setRemoteBusy(bool busy, const QString &statusText) {
    remoteInFlight_ = busy;
    backendSelect_->setEnabled(!busy);
    remoteFieldsWidget_->setEnabled(!busy);
    openRemoteBtn_->setEnabled(!busy);
    pullRemoteBtn_->setEnabled(!busy);
    pushRemoteBtn_->setEnabled(!busy);
    saveJsonBtn_->setEnabled(!busy);
    applyMergeBtn_->setEnabled(!busy && hasRemoteBundle_);

    cancelRemoteBtn_->setVisible(busy);
    cancelRemoteBtn_->setEnabled(busy);
    remoteStatusLabel_->setText(statusText);
    remoteStatusLabel_->setVisible(busy && !statusText.isEmpty());
}

void TeamSyncDialog::scrubRemoteSecrets() noexcept {
    auto scrubInput = [](quesail::ui::TextInput *input) {
        if (!input)
            return;
        const int len = input->text().size();
        if (len > 0)
            input->setText(QString(len, QLatin1Char('\0')));
        input->clear();
    };
    scrubInput(secretPrimaryInput_);
    scrubInput(secretSecondaryInput_);
    scrubInput(sessionTokenInput_);
}

void TeamSyncDialog::cancelRemoteOperation() {
    if (!remoteInFlight_ || !remoteCancel_)
        return;
    remoteCancel_->store(true);
    cancelRemoteBtn_->setEnabled(false);
    remoteStatusLabel_->setText(QStringLiteral("正在取消远程同步"));
}

void TeamSyncDialog::pushRemoteBundle() {
    if (remoteInFlight_)
        return;

    const auto cfg = buildRemoteConfig();
    QString err;
    if (!quesail::validateTeamSyncRemoteConfig(cfg, &err)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("远程配置无效"), err);
        return;
    }

    const auto bundle = buildLocalExportBundle(true);
    const QByteArray previewBytes = quesail::exportTeamBundleJson(bundle);
    QString violation;
    if (!quesail::verifyBundleContainsNoSecrets(previewBytes, &violation)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("安全校验未通过"), violation);
        return;
    }

    auto creds = buildRemoteCredentials();
    if (cfg.backend == quesail::TeamSyncBackend::S3Compatible &&
        (creds.passwordOrAccessKey.trimmed().isEmpty() || creds.secretAccessKey.isEmpty())) {
        creds.scrub();
        quesail::ui::MessageDialog::warning(this, QStringLiteral("缺少凭据"),
                                            QStringLiteral("S3 兼容存储需要填写 Access Key 和 Secret Key。"));
        return;
    }

    remoteCancel_ = quesail::cancellation();
    setRemoteBusy(true, QStringLiteral("正在推送团队配置到远程"));

    struct PushOutcome {
        quesail::TeamSyncRemoteResult result;
    };
    auto outcome = std::make_shared<PushOutcome>();
    auto cancel = remoteCancel_;

    auto *thread = quesail::ui::createGuardedThread(
        "team-sync",
        [outcome, cfg, creds, bundle, cancel]() mutable {
            const auto scrubCreds = qScopeGuard([&] { creds.scrub(); });
            outcome->result = quesail::pushTeamBundleRemote(cfg, creds, bundle, cancel);
        },
        [outcome](const QString &err) {
            outcome->result.ok = false;
            outcome->result.error = err;
        });
    creds.scrub();

    connect(thread, &QThread::finished, this, [this, outcome, bundle]() {
        setRemoteBusy(false);
        const auto &res = outcome->result;
        if (!res.ok) {
            quesail::ui::MessageDialog::warning(this, QStringLiteral("远程推送失败"), res.error);
            return;
        }
        quesail::ui::MessageDialog::information(
            this, QStringLiteral("推送成功"),
            quesail::trText(QStringLiteral("已将 %1 个连接与 %2 个 SQL 片段（零凭据，HTTP %3）推送到远程。"))
                .arg(bundle.connections.size())
                .arg(bundle.snippets.size())
                .arg(res.httpStatus));
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void TeamSyncDialog::pullRemoteBundle() {
    if (remoteInFlight_)
        return;

    const auto cfg = buildRemoteConfig();
    QString err;
    if (!quesail::validateTeamSyncRemoteConfig(cfg, &err)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("远程配置无效"), err);
        return;
    }

    auto creds = buildRemoteCredentials();
    if (cfg.backend == quesail::TeamSyncBackend::S3Compatible &&
        (creds.passwordOrAccessKey.trimmed().isEmpty() || creds.secretAccessKey.isEmpty())) {
        creds.scrub();
        quesail::ui::MessageDialog::warning(this, QStringLiteral("缺少凭据"),
                                            QStringLiteral("S3 兼容存储需要填写 Access Key 和 Secret Key。"));
        return;
    }

    remoteCancel_ = quesail::cancellation();
    setRemoteBusy(true, QStringLiteral("正在从远程拉取团队配置"));

    struct PullOutcome {
        quesail::TeamSyncRemoteResult result;
    };
    auto outcome = std::make_shared<PullOutcome>();
    auto cancel = remoteCancel_;

    const QString sourceLabel =
        cfg.backend == quesail::TeamSyncBackend::S3Compatible
            ? QStringLiteral("S3: %1/%2").arg(cfg.bucket, cfg.objectKey)
            : (cfg.objectKey.isEmpty()
                   ? QStringLiteral("WebDAV: %1").arg(cfg.endpointUrl)
                   : QStringLiteral("WebDAV: %1 (%2)").arg(cfg.endpointUrl, cfg.objectKey));

    auto *thread = quesail::ui::createGuardedThread(
        "team-sync",
        [outcome, cfg, creds, cancel]() mutable {
            const auto scrubCreds = qScopeGuard([&] { creds.scrub(); });
            outcome->result = quesail::pullTeamBundleRemote(cfg, creds, cancel);
        },
        [outcome](const QString &err) {
            outcome->result.ok = false;
            outcome->result.error = err;
        });
    creds.scrub();

    connect(thread, &QThread::finished, this, [this, outcome, sourceLabel]() {
        setRemoteBusy(false);
        const auto &res = outcome->result;
        if (!res.ok) {
            quesail::ui::MessageDialog::warning(this, QStringLiteral("远程拉取失败"), res.error);
            return;
        }

        QString parseErr;
        const quesail::TeamWorkspaceBundle parsed = quesail::importTeamBundleJson(res.payload, &parseErr);
        if (!parseErr.isEmpty()) {
            quesail::ui::MessageDialog::warning(this, QStringLiteral("团队配置导入被拒绝"), parseErr);
            return;
        }

        remoteBundle_ = parsed;
        hasRemoteBundle_ = true;
        remoteFileLabel_->setText(sourceLabel);
        applyMergeBtn_->setEnabled(true);
        recomputeDiffAndMerge();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}
