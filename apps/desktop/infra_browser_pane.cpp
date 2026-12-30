#include "infra_browser_pane.hpp"
#include "components.hpp"
#include "database_job.hpp"
#include "export_paths.hpp"
#include "k8s_ops_dialogs.hpp"
#include "ldap_edit_dialog.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"

#include <QAbstractTableModel>
#include <QApplication>
#include <QClipboard>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QMetaObject>
#include <QPointer>
#include <QProcess>
#include <QSplitter>
#include <QTabWidget>
#include <QTemporaryFile>
#include <QTimer>
#include <QTreeWidgetItem>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace {

constexpr int kCommandTimeoutMs = 30000;
constexpr qint64 kMaxKubeconfigBytes = 2 * 1024 * 1024;

QStringList splitDnComponents(const QString &dn) {
    QStringList parts;
    QString current;
    bool escaped = false;
    for (int i = 0; i < dn.size(); ++i) {
        const QChar ch = dn.at(i);
        if (escaped) {
            current.append(ch);
            escaped = false;
            continue;
        }
        if (ch == QLatin1Char('\\')) {
            current.append(ch);
            escaped = true;
            continue;
        }
        if (ch == QLatin1Char(',')) {
            const QString trimmed = current.trimmed();
            if (!trimmed.isEmpty())
                parts.append(trimmed);
            current.clear();
            continue;
        }
        current.append(ch);
    }
    const QString tail = current.trimmed();
    if (!tail.isEmpty())
        parts.append(tail);
    return parts;
}

void appendBoundedBytes(QByteArray &target, const QByteArray &chunk, qint64 maxBytes, bool *truncated = nullptr) {
    if (chunk.isEmpty())
        return;
    const qint64 remaining = maxBytes - target.size();
    if (remaining <= 0) {
        if (truncated)
            *truncated = true;
        return;
    }
    if (chunk.size() > remaining) {
        target.append(chunk.constData(), static_cast<int>(remaining));
        if (truncated)
            *truncated = true;
    } else {
        target.append(chunk);
    }
}

} // namespace

class InfraBrowserPane::KubeResourceTableModel final : public QAbstractTableModel {
public:
    explicit KubeResourceTableModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setItems(QVector<quesail::KubeResourceItem> items) {
        beginResetModel();
        items_ = std::move(items);
        endResetModel();
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : items_.size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 6;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0:
            return quesail::trText(QStringLiteral("类型"));
        case 1:
            return quesail::trText(QStringLiteral("名称"));
        case 2:
            return quesail::trText(QStringLiteral("命名空间"));
        case 3:
            return quesail::trText(QStringLiteral("状态"));
        case 4:
            return quesail::trText(QStringLiteral("创建时间"));
        case 5:
            return quesail::trText(QStringLiteral("摘要"));
        default:
            return {};
        }
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= items_.size())
            return {};
        const auto &item = items_.at(index.row());
        if (role == Qt::DisplayRole || role == Qt::ToolTipRole) {
            switch (index.column()) {
            case 0:
                return item.kind;
            case 1:
                return item.name;
            case 2:
                return item.ns.isEmpty() ? QStringLiteral("-") : item.ns;
            case 3:
                return item.status;
            case 4:
                return item.ageOrCreated;
            case 5:
                return item.detail;
            default:
                return {};
            }
        }
        return {};
    }

private:
    QVector<quesail::KubeResourceItem> items_;
};

class InfraBrowserPane::LdapAttributeTableModel final : public QAbstractTableModel {
public:
    explicit LdapAttributeTableModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setEntry(const quesail::LdapEntry *entry) {
        beginResetModel();
        rows_.clear();
        if (entry) {
            rows_.append({QStringLiteral("dn"), entry->dn});
            for (const auto &attr : entry->attributes) {
                for (const QString &val : attr.second)
                    rows_.append({attr.first, val});
            }
        }
        endResetModel();
    }

    void clear() { setEntry(nullptr); }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : rows_.size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 2;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        return quesail::trText(section == 0 ? QStringLiteral("属性名") : QStringLiteral("属性值"));
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= rows_.size())
            return {};
        const auto &row = rows_.at(index.row());
        if (role == Qt::DisplayRole || role == Qt::ToolTipRole)
            return index.column() == 0 ? row.first : row.second;
        return {};
    }

    QString formatAllText() const {
        QStringList lines;
        lines.reserve(rows_.size());
        for (const auto &row : rows_)
            lines << QStringLiteral("%1: %2").arg(row.first, row.second);
        return lines.join(QLatin1Char('\n'));
    }

private:
    QVector<QPair<QString, QString>> rows_;
};

InfraBrowserPane::InfraBrowserPane(QWidget *parent) : WorkspacePane(parent) {
    kind = quesail::WorkspaceTabKind::Definition;
    setObjectName(QStringLiteral("infraBrowserPane"));

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(6);

    auto *headerRow = new QHBoxLayout();
    headerRow->setSpacing(8);
    auto *title = new QLabel(QStringLiteral("基础设施资源与目录浏览器"), this);
    titleLabel_ = title;
    title->setObjectName(QStringLiteral("sectionTitle"));
    headerRow->addWidget(title);
    headerRow->addWidget(quesail::ui::makeBadgeLabel(QStringLiteral("只读脱敏浏览"), QStringLiteral("dev"), this));
    headerRow->addStretch();
    root->addLayout(headerRow);

    tabs_ = new QTabWidget(this);
    tabs_->setObjectName(QStringLiteral("infraBrowserTabs"));
    tabs_->addTab(buildKubeTab(), QStringLiteral("Kubernetes 资源"));
    tabs_->addTab(buildLdapTab(), QStringLiteral("LDAP 目录"));
    root->addWidget(tabs_, 1);

    updateKubeActionStates();
    updateLdapActionStates();
}

InfraBrowserPane::InfraBrowserPane(const quesail::ConnectionProfile &profile,
                                   const QString &scope,
                                   const QString &resourceKind,
                                   QWidget *parent)
    : InfraBrowserPane(parent) {
    boundProfile_ = profile;
    profileId = profile.id;
    database = scope;
    if (titleLabel_) {
        titleLabel_->setText(QStringLiteral("%1 · %2").arg(profile.name, quesail::databaseKindName(profile.driver)));
    }
    if (profile.driver == quesail::DatabaseKind::Kubernetes) {
        tabs_->removeTab(1);
        if (!profile.kubernetes.kubeconfigPath.trimmed().isEmpty()) {
            kubeconfigInput_->setText(profile.kubernetes.kubeconfigPath.trimmed());
        }
        if (!profile.kubernetes.context.trimmed().isEmpty()) {
            const QString ctx = profile.kubernetes.context.trimmed();
            kubeContextSelect_->clear();
            kubeContextSelect_->addItem(ctx, ctx);
        }
        const QString ns = !scope.trimmed().isEmpty()
            ? scope.trimmed()
            : (profile.kubernetes.defaultNamespace.trimmed().isEmpty()
                   ? QStringLiteral("default")
                   : profile.kubernetes.defaultNamespace.trimmed());
        kubeNamespaceInput_->setText(ns);
        if (!resourceKind.trimmed().isEmpty()) {
            const int idx = kubeKindSelect_->findData(resourceKind.trimmed().toLower());
            if (idx >= 0) kubeKindSelect_->setCurrentIndex(idx);
        }
        QTimer::singleShot(0, this, [this] { queryKubeResources(); });
    } else if (profile.driver == quesail::DatabaseKind::Ldap) {
        tabs_->removeTab(0);
        const QString scheme = profile.tls ? QStringLiteral("ldaps") : QStringLiteral("ldap");
        const int port = profile.port > 0 ? profile.port : (profile.tls ? 636 : 389);
        ldapUrlInput_->setText(QStringLiteral("%1://%2:%3").arg(scheme, profile.host.trimmed()).arg(port));
        ldapBaseDnInput_->setText(!scope.trimmed().isEmpty() ? scope.trimmed() : profile.ldap.baseDn.trimmed());
        ldapBindDnInput_->setText(profile.user.trimmed());
        ldapFilterInput_->setText(profile.ldap.defaultFilter.trimmed().isEmpty()
                                      ? QStringLiteral("(objectClass=*)")
                                      : profile.ldap.defaultFilter.trimmed());
        ldapStartTlsCheck_->setChecked(!profile.tls && profile.ldap.startTls);
        ldapMaskSecretsCheck_->setChecked(profile.ldap.maskSecrets);
        QTimer::singleShot(0, this, [this] { executeLdapSearch(); });
    }
}

InfraBrowserPane::~InfraBrowserPane() {
    stopAllProcesses();
}

QWidget *InfraBrowserPane::buildKubeTab() {
    using namespace quesail::ui;
    using Icon = QuickActionIcon;

    auto *tab = new QWidget(this);
    auto *layout = new QVBoxLayout(tab);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(6);

    auto *controlCard = new QFrame(tab);
    styleToolbarStrip(controlCard);
    auto *cardLayout = new QVBoxLayout(controlCard);
    cardLayout->setContentsMargins(10, 8, 10, 8);
    cardLayout->setSpacing(6);

    // Row 1: kubeconfig file & context loading
    auto *row1 = new QHBoxLayout();
    row1->setSpacing(6);
    row1->addWidget(new QLabel(QStringLiteral("kubeconfig"), controlCard));
    kubeconfigInput_ = new TextInput(controlCard);
    kubeconfigInput_->setObjectName(QStringLiteral("k8sKubeconfigInput"));
    kubeconfigInput_->setText(QStringLiteral("~/.kube/config"));
    kubeconfigInput_->setPlaceholderText(QStringLiteral("~/.kube/config"));
    row1->addWidget(kubeconfigInput_, 1);

    kubeBrowseBtn_ = new Button(QStringLiteral("选择文件"), QStringLiteral("k8sBrowseConfig"), Icon::Open, controlCard);
    kubeLoadCtxBtn_ = new Button(QStringLiteral("加载上下文"), QStringLiteral("k8sLoadContexts"), Icon::Refresh, controlCard);
    row1->addWidget(kubeBrowseBtn_);
    row1->addWidget(kubeLoadCtxBtn_);
    cardLayout->addLayout(row1);

    // Row 2: context, namespace, kind, query/logs/stop
    auto *row2 = new QHBoxLayout();
    row2->setSpacing(6);
    row2->addWidget(new QLabel(QStringLiteral("上下文"), controlCard));
    kubeContextSelect_ = new Select(controlCard);
    kubeContextSelect_->setObjectName(QStringLiteral("k8sContextSelect"));
    kubeContextSelect_->setMinimumWidth(180);
    kubeContextSelect_->addItem(QStringLiteral("（当前默认上下文）"), QString());
    row2->addWidget(kubeContextSelect_);

    row2->addWidget(new QLabel(QStringLiteral("命名空间"), controlCard));
    kubeNamespaceInput_ = new TextInput(controlCard);
    kubeNamespaceInput_->setObjectName(QStringLiteral("k8sNamespaceInput"));
    kubeNamespaceInput_->setText(QStringLiteral("default"));
    kubeNamespaceInput_->setPlaceholderText(QStringLiteral("留空使用默认命名空间"));
    kubeNamespaceInput_->setMaximumWidth(170);
    row2->addWidget(kubeNamespaceInput_);

    row2->addWidget(new QLabel(QStringLiteral("资源类型"), controlCard));
    kubeKindSelect_ = new Select(controlCard);
    kubeKindSelect_->setObjectName(QStringLiteral("k8sResourceKindSelect"));
    kubeKindSelect_->addItem(QStringLiteral("Pods (pods)"), QStringLiteral("pods"));
    kubeKindSelect_->addItem(QStringLiteral("Deployments (deployments)"), QStringLiteral("deployments"));
    kubeKindSelect_->addItem(QStringLiteral("Services (services)"), QStringLiteral("services"));
    kubeKindSelect_->addItem(QStringLiteral("ConfigMaps (configmaps)"), QStringLiteral("configmaps"));
    kubeKindSelect_->addItem(QStringLiteral("Secrets (secrets)"), QStringLiteral("secrets"));
    row2->addWidget(kubeKindSelect_);

    kubeQueryBtn_ = new Button(QStringLiteral("查询资源"), QStringLiteral("k8sQueryResources"), Icon::Run, controlCard);
    kubeQueryBtn_->setProperty("primary", true);
    kubeLogsBtn_ = new Button(QStringLiteral("查看日志"), QStringLiteral("k8sViewPodLogs"), Icon::Document, controlCard);
    kubeStopBtn_ = new Button(QStringLiteral("停止"), QStringLiteral("k8sStopOp"), Icon::Stop, controlCard);
    kubeStopBtn_->setEnabled(false);

    row2->addWidget(kubeQueryBtn_);
    row2->addWidget(kubeLogsBtn_);
    row2->addWidget(kubeStopBtn_);
    row2->addStretch();
    cardLayout->addLayout(row2);

    kubeStatusLabel_ = new QLabel(QStringLiteral("就绪：可加载 kubeconfig 上下文或直接查询资源"), controlCard);
    kubeStatusLabel_->setObjectName(QStringLiteral("k8sStatusLabel"));
    cardLayout->addWidget(kubeStatusLabel_);

    layout->addWidget(controlCard);

    // Main splitter: table above, detail/logs viewer below
    auto *splitter = new QSplitter(Qt::Vertical, tab);
    splitter->setChildrenCollapsible(false);

    kubeModel_ = new KubeResourceTableModel(this);
    kubeTable_ = new ObjectGrid(splitter);
    kubeTable_->setObjectName(QStringLiteral("k8sResourceTable"));
    kubeTable_->setModel(kubeModel_);
    kubeTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    kubeTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    kubeTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    kubeTable_->setAlternatingRowColors(true);
    kubeTable_->verticalHeader()->hide();
    kubeTable_->horizontalHeader()->setStretchLastSection(true);
    kubeTable_->setColumnWidth(0, 100);
    kubeTable_->setColumnWidth(1, 220);
    kubeTable_->setColumnWidth(2, 130);
    kubeTable_->setColumnWidth(3, 130);
    kubeTable_->setColumnWidth(4, 175);
    splitter->addWidget(kubeTable_);

    auto *detailCard = new QFrame(splitter);
    styleFlatPanel(detailCard);
    auto *detailLayout = new QVBoxLayout(detailCard);
    detailLayout->setContentsMargins(10, 8, 10, 8);
    detailLayout->setSpacing(6);

    auto *detailHeader = new QHBoxLayout();
    detailHeader->setSpacing(8);
    kubeDetailTitle_ = new QLabel(QStringLiteral("资源详情 / Pod 日志"), detailCard);
    kubeDetailTitle_->setObjectName(QStringLiteral("sectionTitle"));
    kubeMaskBadge_ = makeBadgeLabel(QStringLiteral("Secret 已自动脱敏"), QStringLiteral("success"), detailCard);
    kubeStreamLogsBtn_ = new Button(QStringLiteral("实时日志"), QStringLiteral("k8sStreamLogs"), Icon::Document, detailCard);
    kubeYamlBtn_ = new Button(QStringLiteral("YAML/操作"), QStringLiteral("k8sYamlOps"), Icon::Edit, detailCard);
    kubeEventsBtn_ = new Button(QStringLiteral("事件"), QStringLiteral("k8sEvents"), Icon::Refresh, detailCard);
    kubePortForwardBtn_ = new Button(QStringLiteral("端口转发"), QStringLiteral("k8sPortForward"), Icon::Plug, detailCard);
    kubeExecBtn_ = new Button(QStringLiteral("Exec"), QStringLiteral("k8sExec"), Icon::Run, detailCard);
    kubeCopyDetailBtn_ = new Button(QStringLiteral("复制详情"), QStringLiteral("k8sCopyDetail"), Icon::Copy, detailCard);
    detailHeader->addWidget(kubeDetailTitle_);
    detailHeader->addWidget(kubeMaskBadge_);
    detailHeader->addStretch();
    detailHeader->addWidget(kubeStreamLogsBtn_);
    detailHeader->addWidget(kubeYamlBtn_);
    detailHeader->addWidget(kubeEventsBtn_);
    detailHeader->addWidget(kubePortForwardBtn_);
    detailHeader->addWidget(kubeExecBtn_);
    detailHeader->addWidget(kubeCopyDetailBtn_);
    detailLayout->addLayout(detailHeader);

    kubeDetailView_ = new MultiLineInput(detailCard);
    kubeDetailView_->setObjectName(QStringLiteral("k8sDetailView"));
    kubeDetailView_->setReadOnly(true);
    kubeDetailView_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    detailLayout->addWidget(kubeDetailView_, 1);

    splitter->addWidget(detailCard);
    splitter->setSizes({290, 240});
    layout->addWidget(splitter, 1);

    connect(kubeBrowseBtn_, &QToolButton::clicked, this, &InfraBrowserPane::browseKubeconfigFile);
    connect(kubeLoadCtxBtn_, &QToolButton::clicked, this, &InfraBrowserPane::loadKubeContexts);
    connect(kubeQueryBtn_, &QToolButton::clicked, this, &InfraBrowserPane::queryKubeResources);
    connect(kubeLogsBtn_, &QToolButton::clicked, this, &InfraBrowserPane::viewSelectedPodLogs);
    connect(kubeStreamLogsBtn_, &QToolButton::clicked, this, &InfraBrowserPane::openK8sLogsDialog);
    connect(kubeYamlBtn_, &QToolButton::clicked, this, &InfraBrowserPane::openK8sYamlDialog);
    connect(kubeEventsBtn_, &QToolButton::clicked, this, &InfraBrowserPane::openK8sEventsDialog);
    connect(kubePortForwardBtn_, &QToolButton::clicked, this, &InfraBrowserPane::openK8sPortForwardDialog);
    connect(kubeExecBtn_, &QToolButton::clicked, this, &InfraBrowserPane::openK8sExecDialog);
    connect(kubeStopBtn_, &QToolButton::clicked, this, &InfraBrowserPane::stopKubeOperation);
    connect(kubeCopyDetailBtn_, &QToolButton::clicked, this, &InfraBrowserPane::copyKubeDetail);

    connect(kubeContextSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (idx >= 0 && idx < kubeContexts_.size()) {
            const QString defaultNs = kubeContexts_.at(idx).defaultNamespace;
            if (!defaultNs.isEmpty())
                kubeNamespaceInput_->setText(defaultNs);
        }
    });

    connect(kubeTable_->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
            [this](const QModelIndex &current, const QModelIndex &) {
                onKubeResourceSelected(current.row());
            });

    return tab;
}

QWidget *InfraBrowserPane::buildLdapTab() {
    using namespace quesail::ui;
    using Icon = QuickActionIcon;

    auto *tab = new QWidget(this);
    auto *layout = new QVBoxLayout(tab);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(6);

    auto *formCard = new QFrame(tab);
    styleCardPanel(formCard);
    auto *cardLayout = new QVBoxLayout(formCard);
    cardLayout->setContentsMargins(10, 8, 10, 8);
    cardLayout->setSpacing(6);

    auto *grid = new QGridLayout();
    grid->setHorizontalSpacing(8);
    grid->setVerticalSpacing(6);

    ldapUrlInput_ = new TextInput(formCard);
    ldapUrlInput_->setObjectName(QStringLiteral("ldapUrlInput"));
    ldapUrlInput_->setPlaceholderText(QStringLiteral("ldaps://ldap.example.com:636"));

    ldapBaseDnInput_ = new TextInput(formCard);
    ldapBaseDnInput_->setObjectName(QStringLiteral("ldapBaseDnInput"));
    ldapBaseDnInput_->setPlaceholderText(QStringLiteral("dc=example,dc=com"));

    ldapBindDnInput_ = new TextInput(formCard);
    ldapBindDnInput_->setObjectName(QStringLiteral("ldapBindDnInput"));
    ldapBindDnInput_->setPlaceholderText(QStringLiteral("cn=readonly,dc=example,dc=com（留空则匿名绑定）"));

    ldapFilterInput_ = new TextInput(formCard);
    ldapFilterInput_->setObjectName(QStringLiteral("ldapFilterInput"));
    ldapFilterInput_->setText(QStringLiteral("(objectClass=*)"));
    ldapFilterInput_->setPlaceholderText(QStringLiteral("(objectClass=*)"));

    grid->addWidget(new QLabel(QStringLiteral("LDAP URL"), formCard), 0, 0);
    grid->addWidget(ldapUrlInput_, 0, 1);
    grid->addWidget(new QLabel(QStringLiteral("Base DN"), formCard), 0, 2);
    grid->addWidget(ldapBaseDnInput_, 0, 3);

    grid->addWidget(new QLabel(QStringLiteral("Bind DN"), formCard), 1, 0);
    grid->addWidget(ldapBindDnInput_, 1, 1);
    grid->addWidget(new QLabel(QStringLiteral("Filter"), formCard), 1, 2);
    grid->addWidget(ldapFilterInput_, 1, 3);
    grid->setColumnStretch(1, 1);
    grid->setColumnStretch(3, 1);
    cardLayout->addLayout(grid);

    auto *actionRow = new QHBoxLayout();
    actionRow->setSpacing(8);
    ldapStartTlsCheck_ = new CheckBox(QStringLiteral("启用 StartTLS (-ZZ)"), formCard);
    ldapStartTlsCheck_->setObjectName(QStringLiteral("ldapStartTlsCheck"));
    ldapMaskSecretsCheck_ = new CheckBox(QStringLiteral("脱敏密码属性 (userPassword / unicodePwd)"), formCard);
    ldapMaskSecretsCheck_->setObjectName(QStringLiteral("ldapMaskSecretsCheck"));
    ldapMaskSecretsCheck_->setChecked(true);

    ldapSearchBtn_ = new Button(QStringLiteral("执行检索"), QStringLiteral("ldapRunSearch"), Icon::Search, formCard);
    ldapSearchBtn_->setProperty("primary", true);
    ldapStopBtn_ = new Button(QStringLiteral("停止"), QStringLiteral("ldapStopSearch"), Icon::Stop, formCard);
    ldapStopBtn_->setEnabled(false);

    actionRow->addWidget(ldapStartTlsCheck_);
    actionRow->addWidget(ldapMaskSecretsCheck_);
    actionRow->addStretch();
    actionRow->addWidget(ldapSearchBtn_);
    actionRow->addWidget(ldapStopBtn_);
    cardLayout->addLayout(actionRow);

    ldapStatusLabel_ = new QLabel(QStringLiteral("提示：口令不通过命令行参数传递，也不保存在会话状态中"), formCard);
    ldapStatusLabel_->setObjectName(QStringLiteral("ldapStatusLabel"));
    cardLayout->addWidget(ldapStatusLabel_);

    layout->addWidget(formCard);

    // Main splitter: DN tree on left, attribute table on right
    auto *splitter = new QSplitter(Qt::Horizontal, tab);
    splitter->setChildrenCollapsible(false);

    auto *treeCard = new QFrame(splitter);
    styleFlatPanel(treeCard);
    auto *treeLayout = new QVBoxLayout(treeCard);
    treeLayout->setContentsMargins(8, 8, 8, 8);
    treeLayout->setSpacing(6);
    treeLayout->addWidget(new QLabel(QStringLiteral("目录树（DN）"), treeCard));
    ldapTree_ = new ObjectTree(treeCard);
    ldapTree_->setObjectName(QStringLiteral("ldapDnTree"));
    ldapTree_->setHeaderHidden(true);
    treeLayout->addWidget(ldapTree_, 1);
    splitter->addWidget(treeCard);

    auto *attrCard = new QFrame(splitter);
    styleFlatPanel(attrCard);
    auto *attrLayout = new QVBoxLayout(attrCard);
    attrLayout->setContentsMargins(8, 8, 8, 8);
    attrLayout->setSpacing(6);

    auto *attrHeader = new QHBoxLayout();
    attrHeader->setSpacing(8);
    ldapEntryTitle_ = new QLabel(QStringLiteral("条目属性"), attrCard);
    ldapEntryTitle_->setObjectName(QStringLiteral("sectionTitle"));
    ldapMaskBadge_ = makeBadgeLabel(QStringLiteral("敏感属性脱敏"), QStringLiteral("success"), attrCard);
    ldapNewBtn_ = new Button(QStringLiteral("新建条目"), QStringLiteral("ldapNewEntry"), Icon::Add, attrCard);
    ldapEditBtn_ = new Button(QStringLiteral("编辑条目"), QStringLiteral("ldapEditEntry"), Icon::Edit, attrCard);
    ldapCopyBtn_ = new Button(QStringLiteral("复制条目"), QStringLiteral("ldapCopyEntry"), Icon::Copy, attrCard);
    attrHeader->addWidget(ldapEntryTitle_, 1);
    attrHeader->addWidget(ldapMaskBadge_);
    attrHeader->addWidget(ldapNewBtn_);
    attrHeader->addWidget(ldapEditBtn_);
    attrHeader->addWidget(ldapCopyBtn_);
    attrLayout->addLayout(attrHeader);

    ldapAttrModel_ = new LdapAttributeTableModel(this);
    ldapAttrTable_ = new ObjectGrid(attrCard);
    ldapAttrTable_->setObjectName(QStringLiteral("ldapAttrTable"));
    ldapAttrTable_->setModel(ldapAttrModel_);
    ldapAttrTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    ldapAttrTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    ldapAttrTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    ldapAttrTable_->setAlternatingRowColors(true);
    ldapAttrTable_->verticalHeader()->hide();
    ldapAttrTable_->horizontalHeader()->setStretchLastSection(true);
    ldapAttrTable_->setColumnWidth(0, 190);
    attrLayout->addWidget(ldapAttrTable_, 1);
    splitter->addWidget(attrCard);

    splitter->setSizes({310, 520});
    layout->addWidget(splitter, 1);

    connect(ldapSearchBtn_, &QToolButton::clicked, this, &InfraBrowserPane::executeLdapSearch);
    connect(ldapStopBtn_, &QToolButton::clicked, this, &InfraBrowserPane::stopLdapOperation);
    connect(ldapCopyBtn_, &QToolButton::clicked, this, &InfraBrowserPane::copyLdapEntryDetails);
    connect(ldapNewBtn_, &QToolButton::clicked, this, [this] { openLdapEditDialog(true); });
    connect(ldapEditBtn_, &QToolButton::clicked, this, [this] { openLdapEditDialog(false); });
    connect(ldapTree_, &QTreeWidget::itemSelectionChanged, this, &InfraBrowserPane::onLdapTreeSelectionChanged);
    connect(ldapMaskSecretsCheck_, &QCheckBox::toggled, this, [this](bool checked) {
        ldapMaskBadge_->setVisible(checked);
    });

    return tab;
}

QJsonObject InfraBrowserPane::sessionState() const {
    // Passwords/secrets are never persisted in sessionState.
    return {
        {QStringLiteral("kind"), QStringLiteral("infraBrowser")},
        {QStringLiteral("activeTab"), tabs_ ? tabs_->currentIndex() : 0},
        {QStringLiteral("kubeconfigPath"), kubeconfigInput_ ? kubeconfigInput_->text().trimmed() : QString()},
        {QStringLiteral("k8sContext"), kubeContextSelect_ ? kubeContextSelect_->currentData().toString() : QString()},
        {QStringLiteral("k8sNamespace"), kubeNamespaceInput_ ? kubeNamespaceInput_->text().trimmed() : QString()},
        {QStringLiteral("k8sResourceKind"), kubeKindSelect_ ? kubeKindSelect_->currentData().toString() : QString()},
        {QStringLiteral("ldapUrl"), ldapUrlInput_ ? ldapUrlInput_->text().trimmed() : QString()},
        {QStringLiteral("ldapBaseDn"), ldapBaseDnInput_ ? ldapBaseDnInput_->text().trimmed() : QString()},
        {QStringLiteral("ldapBindDn"), ldapBindDnInput_ ? ldapBindDnInput_->text().trimmed() : QString()},
        {QStringLiteral("ldapFilter"), ldapFilterInput_ ? ldapFilterInput_->text().trimmed() : QString()},
        {QStringLiteral("ldapStartTls"), ldapStartTlsCheck_ ? ldapStartTlsCheck_->isChecked() : false},
        {QStringLiteral("ldapMaskSecrets"), ldapMaskSecretsCheck_ ? ldapMaskSecretsCheck_->isChecked() : true},
    };
}

void InfraBrowserPane::restoreSessionState(const QJsonObject &state) {
    if (tabs_) {
        const int idx = state.value(QStringLiteral("activeTab")).toInt(0);
        if (idx >= 0 && idx < tabs_->count())
            tabs_->setCurrentIndex(idx);
    }
    if (kubeconfigInput_ && state.contains(QStringLiteral("kubeconfigPath")))
        kubeconfigInput_->setText(state.value(QStringLiteral("kubeconfigPath")).toString());
    if (kubeNamespaceInput_ && state.contains(QStringLiteral("k8sNamespace")))
        kubeNamespaceInput_->setText(state.value(QStringLiteral("k8sNamespace")).toString());
    if (kubeKindSelect_ && state.contains(QStringLiteral("k8sResourceKind"))) {
        const int idx = kubeKindSelect_->findData(state.value(QStringLiteral("k8sResourceKind")).toString());
        if (idx >= 0)
            kubeKindSelect_->setCurrentIndex(idx);
    }
    if (kubeContextSelect_ && state.contains(QStringLiteral("k8sContext"))) {
        const QString savedCtx = state.value(QStringLiteral("k8sContext")).toString();
        if (!savedCtx.isEmpty()) {
            const int existing = kubeContextSelect_->findData(savedCtx);
            if (existing >= 0) {
                kubeContextSelect_->setCurrentIndex(existing);
            } else {
                kubeContextSelect_->addItem(savedCtx, savedCtx);
                kubeContextSelect_->setCurrentIndex(kubeContextSelect_->count() - 1);
            }
        }
    }
    if (ldapUrlInput_ && state.contains(QStringLiteral("ldapUrl")))
        ldapUrlInput_->setText(state.value(QStringLiteral("ldapUrl")).toString());
    if (ldapBaseDnInput_ && state.contains(QStringLiteral("ldapBaseDn")))
        ldapBaseDnInput_->setText(state.value(QStringLiteral("ldapBaseDn")).toString());
    if (ldapBindDnInput_ && state.contains(QStringLiteral("ldapBindDn")))
        ldapBindDnInput_->setText(state.value(QStringLiteral("ldapBindDn")).toString());
    if (ldapFilterInput_ && state.contains(QStringLiteral("ldapFilter"))) {
        const QString f = state.value(QStringLiteral("ldapFilter")).toString();
        if (!f.isEmpty())
            ldapFilterInput_->setText(f);
    }
    if (ldapStartTlsCheck_ && state.contains(QStringLiteral("ldapStartTls")))
        ldapStartTlsCheck_->setChecked(state.value(QStringLiteral("ldapStartTls")).toBool(false));
    if (ldapMaskSecretsCheck_ && state.contains(QStringLiteral("ldapMaskSecrets")))
        ldapMaskSecretsCheck_->setChecked(state.value(QStringLiteral("ldapMaskSecrets")).toBool(true));
}

QString InfraBrowserPane::resolvedKubeconfigPath() const {
    QString raw = kubeconfigInput_ ? kubeconfigInput_->text().trimmed() : QString();
    if (raw == QLatin1String("~"))
        return QDir::homePath();
    if (raw.startsWith(QStringLiteral("~/")))
        return QDir::homePath() + raw.mid(1);
    return raw;
}

QProcessEnvironment InfraBrowserPane::kubeProcessEnvironment() const {
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    const QString path = resolvedKubeconfigPath();
    if (!path.isEmpty())
        env.insert(QStringLiteral("KUBECONFIG"), path);
    return env;
}

void InfraBrowserPane::browseKubeconfigFile() {
    const QString current = resolvedKubeconfigPath();
    const QString chosen = QFileDialog::getOpenFileName(
        this, QStringLiteral("选择 kubeconfig 文件"),
        quesail::ui::defaultOpenDirectory(this, current), QStringLiteral("所有文件 (*)"));
    if (chosen.isEmpty())
        return;
    kubeconfigInput_->setText(chosen);
    loadKubeContexts();
}

void InfraBrowserPane::loadKubeContexts() {
    if (kubeBusy_)
        return;

    const QString path = resolvedKubeconfigPath();
    if (path.isEmpty()) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("缺少 kubeconfig"), QStringLiteral("请填写 kubeconfig 文件路径"));
        return;
    }

    const quint64 gen = ++kubeGeneration_;
    kubeBusy_ = true;
    kubeCancel_ = std::make_shared<std::atomic_bool>(false);
    updateKubeActionStates();
    kubeStatusLabel_->setText(QStringLiteral("正在读取 kubeconfig 上下文…"));

    struct KubeContextsLoadResult {
        QVector<quesail::KubeContextInfo> parsed;
        QString currentCtx;
        QString errorText;
        bool wasCancelled = false;
    };

    QPointer<InfraBrowserPane> guard(this);
    const auto cancel = kubeCancel_;

    runDatabaseJob(
        this,
        [path, cancel]() -> KubeContextsLoadResult {
            KubeContextsLoadResult out;
            QFile file(path);
            if (!file.exists()) {
                out.errorText = quesail::trText(QStringLiteral("找不到 kubeconfig 文件：%1")).arg(path);
            } else if (!file.open(QIODevice::ReadOnly)) {
                out.errorText = quesail::trText(QStringLiteral("无法读取 kubeconfig：%1")).arg(file.errorString());
            } else if (!cancel->load()) {
                const QByteArray bytes = file.read(kMaxKubeconfigBytes);
                if (bytes.size() >= kMaxKubeconfigBytes && !file.atEnd()) {
                    out.errorText = QStringLiteral("kubeconfig 文件超过 2 MiB 上限");
                } else {
                    out.parsed = quesail::parseKubeconfigYaml(QString::fromUtf8(bytes), &out.currentCtx);
                }
            }
            out.wasCancelled = cancel->load();
            return out;
        },
        [guard, gen](std::optional<KubeContextsLoadResult> jobOut, const QString &jobError) {
            if (!guard || gen != guard->kubeGeneration_)
                return;
            guard->kubeBusy_ = false;
            guard->updateKubeActionStates();
            if (!jobOut) {
                guard->kubeStatusLabel_->setText(jobError);
                quesail::ui::MessageDialog::warning(guard, QStringLiteral("加载上下文失败"), jobError);
                return;
            }
            if (jobOut->wasCancelled) {
                guard->kubeStatusLabel_->setText(QStringLiteral("已停止加载 kubeconfig"));
                return;
            }
            if (!jobOut->errorText.isEmpty()) {
                guard->kubeStatusLabel_->setText(jobOut->errorText);
                quesail::ui::MessageDialog::warning(guard, QStringLiteral("加载上下文失败"), jobOut->errorText);
                return;
            }

            guard->kubeContexts_ = std::move(jobOut->parsed);
            guard->kubeContextSelect_->clear();
            if (guard->kubeContexts_.isEmpty()) {
                guard->kubeContextSelect_->addItem(QStringLiteral("（未解析到上下文）"), QString());
                guard->kubeStatusLabel_->setText(QStringLiteral("未在 kubeconfig 中找到上下文"));
                return;
            }

            int currentIdx = 0;
            for (int i = 0; i < guard->kubeContexts_.size(); ++i) {
                const auto &ctx = guard->kubeContexts_.at(i);
                const QString label = ctx.isCurrent
                                          ? quesail::trText(QStringLiteral("%1（当前）")).arg(ctx.name)
                                          : ctx.name;
                guard->kubeContextSelect_->addItem(label, ctx.name);
                if (ctx.isCurrent)
                    currentIdx = i;
            }
            guard->kubeContextSelect_->setCurrentIndex(currentIdx);
            const QString defaultNs = guard->kubeContexts_.at(currentIdx).defaultNamespace;
            if (!defaultNs.isEmpty())
                guard->kubeNamespaceInput_->setText(defaultNs);

            guard->kubeStatusLabel_->setText(
                quesail::trText(QStringLiteral("已加载 %1 个上下文（当前：%2）"))
                    .arg(guard->kubeContexts_.size())
                    .arg(jobOut->currentCtx.isEmpty() ? QStringLiteral("未指定") : jobOut->currentCtx));
        });
}

void InfraBrowserPane::queryKubeResources() {
    if (kubeBusy_)
        return;

    const QString context = kubeContextSelect_->currentData().toString();
    const QString ns = kubeNamespaceInput_->text().trimmed();
    const QString resourceKind = kubeKindSelect_->currentData().toString();

    QStringList args = quesail::buildKubectlArgs(context, ns, resourceKind);
    const QString kubePath = resolvedKubeconfigPath();
    if (!kubePath.isEmpty())
        args = QStringList{QStringLiteral("--kubeconfig"), kubePath} + args;
    QString k8sToken;
    if (boundProfile_ && boundProfile_->driver == quesail::DatabaseKind::Kubernetes) {
        const QString host = boundProfile_->host.trimmed();
        if (!host.isEmpty()) {
            QString serverUrl = host.contains(QStringLiteral("://"))
                ? host
                : QStringLiteral("%1://%2:%3")
                      .arg(boundProfile_->tls ? QStringLiteral("https") : QStringLiteral("http"), host)
                      .arg(boundProfile_->port > 0 ? boundProfile_->port : 6443);
            args << QStringLiteral("--server") << serverUrl;
        }
        if (boundProfile_->kubernetes.insecureSkipTlsVerify)
            args << QStringLiteral("--insecure-skip-tls-verify=true");
        if (!boundProfile_->password.isEmpty()) {
            k8sToken = boundProfile_->password;
            args << QStringLiteral("--token=%1").arg(k8sToken);
        }
    }

    const quint64 gen = ++kubeGeneration_;
    kubeBusy_ = true;
    kubeCancel_ = std::make_shared<std::atomic_bool>(false);
    updateKubeActionStates();
    kubeStatusLabel_->setText(quesail::trText(QStringLiteral("正在查询 Kubernetes %1…")).arg(resourceKind));

    QPointer<InfraBrowserPane> guard(this);
    const auto env = kubeProcessEnvironment();

    launchProcessTask(
        QStringLiteral("kubectl"), args, env, kubeCancel_,
        [guard, gen, resourceKind, k8sToken](CommandOutput output) {
            if (!guard || gen != guard->kubeGeneration_)
                return;
            guard->kubeBusy_ = false;
            guard->updateKubeActionStates();

            if (output.cancelled) {
                guard->kubeStatusLabel_->setText(QStringLiteral("已停止资源查询"));
                return;
            }
            if (!output.started || output.timedOut || output.exitCode != 0) {
                QString err = !output.errorText.isEmpty()
                                        ? output.errorText
                                        : (!output.stderrText.trimmed().isEmpty()
                                               ? output.stderrText.trimmed()
                                               : quesail::trText(QStringLiteral("kubectl 退出码 %1")).arg(output.exitCode));
                if (!k8sToken.isEmpty()) err.replace(k8sToken, QStringLiteral("******"));
                guard->kubeStatusLabel_->setText(err);
                quesail::ui::MessageDialog::warning(guard, QStringLiteral("查询 Kubernetes 资源失败"), err);
                return;
            }

            guard->kubeResources_ = quesail::parseKubectlResourceListJson(output.stdoutBytes, resourceKind);
            guard->kubeModel_->setItems(guard->kubeResources_);
            guard->kubeDetailView_->clear();
            guard->kubeDetailTitle_->setText(QStringLiteral("资源详情 / Pod 日志"));

            if (!guard->kubeResources_.isEmpty()) {
                guard->kubeTable_->selectRow(0);
                guard->onKubeResourceSelected(0);
            }
            guard->updateKubeActionStates();

            QString msg = quesail::trText(QStringLiteral("共返回 %1 个 %2 资源")).arg(guard->kubeResources_.size()).arg(resourceKind);
            if (output.outputTruncated)
                msg += QStringLiteral("（输出超过 4 MiB 上限，已截断）");
            guard->kubeStatusLabel_->setText(msg);
        });
}

void InfraBrowserPane::viewSelectedPodLogs() {
    if (kubeBusy_)
        return;

    const int row = kubeTable_->currentIndex().row();
    if (row < 0 || row >= kubeResources_.size()) {
        quesail::ui::MessageDialog::information(this, QStringLiteral("未选择资源"), QStringLiteral("请先在表格中选择一个 Pod"));
        return;
    }

    const auto &item = kubeResources_.at(row);
    if (item.kind.compare(QStringLiteral("Pod"), Qt::CaseInsensitive) != 0) {
        quesail::ui::MessageDialog::information(this, QStringLiteral("仅支持 Pod 日志"), QStringLiteral("当前选中的资源不是 Pod"));
        return;
    }

    const QString context = kubeContextSelect_->currentData().toString();
    const QString ns = item.ns.isEmpty() ? kubeNamespaceInput_->text().trimmed() : item.ns;
    QStringList args = quesail::buildKubectlLogsArgs(context, ns, item.name, 200);
    if (args.isEmpty()) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("参数无效"), QStringLiteral("Pod 名称无效"));
        return;
    }

    const QString kubePath = resolvedKubeconfigPath();
    if (!kubePath.isEmpty())
        args = QStringList{QStringLiteral("--kubeconfig"), kubePath} + args;
    QString k8sToken;
    if (boundProfile_ && boundProfile_->driver == quesail::DatabaseKind::Kubernetes) {
        const QString host = boundProfile_->host.trimmed();
        if (!host.isEmpty()) {
            QString serverUrl = host.contains(QStringLiteral("://"))
                ? host
                : QStringLiteral("%1://%2:%3")
                      .arg(boundProfile_->tls ? QStringLiteral("https") : QStringLiteral("http"), host)
                      .arg(boundProfile_->port > 0 ? boundProfile_->port : 6443);
            args << QStringLiteral("--server") << serverUrl;
        }
        if (boundProfile_->kubernetes.insecureSkipTlsVerify)
            args << QStringLiteral("--insecure-skip-tls-verify=true");
        if (!boundProfile_->password.isEmpty()) {
            k8sToken = boundProfile_->password;
            args << QStringLiteral("--token=%1").arg(k8sToken);
        }
    }

    const quint64 gen = ++kubeGeneration_;
    kubeBusy_ = true;
    kubeCancel_ = std::make_shared<std::atomic_bool>(false);
    updateKubeActionStates();
    kubeStatusLabel_->setText(quesail::trText(QStringLiteral("正在读取 Pod %1 日志…")).arg(item.name));

    QPointer<InfraBrowserPane> guard(this);
    const QString podName = item.name;
    const auto env = kubeProcessEnvironment();

    launchProcessTask(
        QStringLiteral("kubectl"), args, env, kubeCancel_,
        [guard, gen, podName, k8sToken](CommandOutput output) {
            if (!guard || gen != guard->kubeGeneration_)
                return;
            guard->kubeBusy_ = false;
            guard->updateKubeActionStates();

            if (output.cancelled) {
                guard->kubeStatusLabel_->setText(QStringLiteral("已停止读取日志"));
                return;
            }
            if (!output.started || output.timedOut || output.exitCode != 0) {
                QString err = !output.errorText.isEmpty()
                                        ? output.errorText
                                        : (!output.stderrText.trimmed().isEmpty()
                                               ? output.stderrText.trimmed()
                                               : quesail::trText(QStringLiteral("kubectl logs 退出码 %1")).arg(output.exitCode));
                if (!k8sToken.isEmpty()) err.replace(k8sToken, QStringLiteral("******"));
                guard->kubeStatusLabel_->setText(err);
                quesail::ui::MessageDialog::warning(guard, QStringLiteral("获取 Pod 日志失败"), err);
                return;
            }

            guard->kubeDetailTitle_->setText(quesail::trText(QStringLiteral("Pod 日志：%1（最近 200 行）")).arg(podName));
            const QString logText = QString::fromUtf8(output.stdoutBytes);
            guard->kubeDetailView_->setPlainText(logText.isEmpty() ? QStringLiteral("（无日志输出）") : logText);
            guard->kubeStatusLabel_->setText(output.outputTruncated
                                                 ? QStringLiteral("日志已加载（超过 4 MiB 上限，已截断）")
                                                 : quesail::trText(QStringLiteral("已加载 Pod %1 日志")).arg(podName));
        });
}

void InfraBrowserPane::stopKubeOperation() {
    cancelTrackedProcesses(kubeCancel_);
    ++kubeGeneration_;
    kubeBusy_ = false;
    updateKubeActionStates();
    kubeStatusLabel_->setText(QStringLiteral("正在停止 Kubernetes 操作…"));
}

void InfraBrowserPane::onKubeResourceSelected(int row) {
    if (row < 0 || row >= kubeResources_.size()) {
        kubeDetailTitle_->setText(QStringLiteral("资源详情 / Pod 日志"));
        kubeDetailView_->clear();
        updateKubeActionStates();
        return;
    }
    const auto &item = kubeResources_.at(row);
    kubeDetailTitle_->setText(QStringLiteral("%1：%2").arg(item.kind, item.name));
    kubeDetailView_->setPlainText(item.yamlOrJsonSummary);
    updateKubeActionStates();
}

void InfraBrowserPane::copyKubeDetail() {
    QApplication::clipboard()->setText(kubeDetailView_->toPlainText());
    kubeStatusLabel_->setText(QStringLiteral("已复制资源详情到剪贴板"));
}

void InfraBrowserPane::updateKubeActionStates() {
    const bool busy = kubeBusy_;
    kubeconfigInput_->setEnabled(!busy);
    kubeBrowseBtn_->setEnabled(!busy);
    kubeLoadCtxBtn_->setEnabled(!busy);
    kubeContextSelect_->setEnabled(!busy);
    kubeNamespaceInput_->setEnabled(!busy);
    kubeKindSelect_->setEnabled(!busy);
    kubeQueryBtn_->setEnabled(!busy);

    const int row = kubeTable_->currentIndex().row();
    const bool hasRow = (row >= 0 && row < kubeResources_.size());
    const bool isPod = (hasRow && kubeResources_.at(row).kind.compare(QStringLiteral("Pod"), Qt::CaseInsensitive) == 0);
    kubeLogsBtn_->setEnabled(!busy && isPod);
    if (kubeStreamLogsBtn_) kubeStreamLogsBtn_->setEnabled(isPod);
    if (kubeYamlBtn_) kubeYamlBtn_->setEnabled(hasRow);
    if (kubeExecBtn_) kubeExecBtn_->setEnabled(isPod);
    kubeStopBtn_->setEnabled(busy);
    kubeCopyDetailBtn_->setEnabled(!kubeDetailView_->toPlainText().isEmpty());
}

void InfraBrowserPane::executeLdapSearch() {
    if (ldapBusy_)
        return;

    const QString url = ldapUrlInput_->text().trimmed();
    QString scheme;
    QString host;
    int port = 0;
    QString urlErr;
    if (!quesail::parseLdapUrl(url, scheme, host, port, urlErr)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("LDAP URL 无效"), urlErr);
        return;
    }

    const QString filter = ldapFilterInput_->text().trimmed();
    QString filterErr;
    if (!quesail::validateLdapFilter(filter, &filterErr)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("LDAP 过滤条件无效"), filterErr);
        return;
    }

    quesail::LdapConnectionSpec spec;
    spec.url = url;
    spec.baseDn = ldapBaseDnInput_->text().trimmed();
    spec.bindDn = ldapBindDnInput_->text().trimmed();
    spec.startTls = ldapStartTlsCheck_->isChecked();

    QStringList args = quesail::buildLdapSearchArgs(spec, filter, 200);
    std::shared_ptr<QTemporaryFile> pwFile;
    if (boundProfile_ && boundProfile_->driver == quesail::DatabaseKind::Ldap &&
        !spec.bindDn.isEmpty() && !boundProfile_->password.isEmpty()) {
        pwFile = std::make_shared<QTemporaryFile>();
        pwFile->setAutoRemove(true);
        if (pwFile->open()) {
            pwFile->setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
            pwFile->write(boundProfile_->password.toUtf8());
            pwFile->flush();
            pwFile->close();
            args << QStringLiteral("-y") << pwFile->fileName();
        }
    }
    const bool maskSecrets = ldapMaskSecretsCheck_->isChecked();

    const quint64 gen = ++ldapGeneration_;
    ldapBusy_ = true;
    ldapCancel_ = std::make_shared<std::atomic_bool>(false);
    updateLdapActionStates();
    ldapStatusLabel_->setText(quesail::trText(QStringLiteral("正在检索 %1://%2:%3…")).arg(scheme, host).arg(port));

    QPointer<InfraBrowserPane> guard(this);
    const QProcessEnvironment env = QProcessEnvironment::systemEnvironment();

    launchProcessTask(
        QStringLiteral("ldapsearch"), args, env, ldapCancel_,
        [guard, gen, maskSecrets, pwFile](CommandOutput output) {
            if (!guard || gen != guard->ldapGeneration_)
                return;
            guard->ldapBusy_ = false;
            guard->updateLdapActionStates();

            if (output.cancelled) {
                guard->ldapStatusLabel_->setText(QStringLiteral("已停止 LDAP 检索"));
                return;
            }
            if (!output.started || output.timedOut || output.exitCode != 0) {
                const QString err = !output.errorText.isEmpty()
                                        ? output.errorText
                                        : (!output.stderrText.trimmed().isEmpty()
                                               ? output.stderrText.trimmed()
                                               : quesail::trText(QStringLiteral("ldapsearch 退出码 %1")).arg(output.exitCode));
                guard->ldapStatusLabel_->setText(err);
                quesail::ui::MessageDialog::warning(guard, QStringLiteral("LDAP 检索失败"), err);
                return;
            }

            const QString ldif = QString::fromUtf8(output.stdoutBytes);
            guard->ldapEntries_ = quesail::parseLdifEntries(ldif, maskSecrets);
            guard->populateLdapTree();

            QString msg = quesail::trText(QStringLiteral("共解析 %1 条 LDAP 目录条目")).arg(guard->ldapEntries_.size());
            if (output.outputTruncated)
                msg += QStringLiteral("（输出超过 4 MiB 上限，已截断）");
            guard->ldapStatusLabel_->setText(msg);
        });
}

void InfraBrowserPane::stopLdapOperation() {
    cancelTrackedProcesses(ldapCancel_);
    ++ldapGeneration_;
    ldapBusy_ = false;
    updateLdapActionStates();
    ldapStatusLabel_->setText(QStringLiteral("正在停止 LDAP 检索…"));
}

void InfraBrowserPane::populateLdapTree() {
    ldapTree_->clear();
    ldapAttrModel_->clear();
    ldapEntryTitle_->setText(QStringLiteral("条目属性"));

    QTreeWidgetItem *firstEntryItem = nullptr;
    for (int i = 0; i < ldapEntries_.size(); ++i) {
        const auto &entry = ldapEntries_.at(i);
        const QStringList rdns = splitDnComponents(entry.dn);
        if (rdns.isEmpty())
            continue;

        QTreeWidgetItem *parent = nullptr;
        QStringList accumulated;
        for (int r = rdns.size() - 1; r >= 0; --r) {
            const QString &rdn = rdns.at(r);
            accumulated.prepend(rdn);
            const QString nodeDn = accumulated.join(QLatin1Char(','));

            QTreeWidgetItem *found = nullptr;
            const int childCount = parent ? parent->childCount() : ldapTree_->topLevelItemCount();
            for (int c = 0; c < childCount; ++c) {
                QTreeWidgetItem *candidate = parent ? parent->child(c) : ldapTree_->topLevelItem(c);
                if (candidate->data(0, Qt::UserRole + 1).toString().compare(nodeDn, Qt::CaseInsensitive) == 0) {
                    found = candidate;
                    break;
                }
            }
            if (!found) {
                found = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(ldapTree_);
                found->setText(0, rdn);
                found->setToolTip(0, nodeDn);
                found->setData(0, Qt::UserRole, -1);
                found->setData(0, Qt::UserRole + 1, nodeDn);
                found->setIcon(0, quesail::ui::objectIcon(r == 0 ? QStringLiteral("users") : QStringLiteral("schema"), r > 0));
            }
            parent = found;
        }
        if (parent) {
            parent->setData(0, Qt::UserRole, i);
            parent->setIcon(0, quesail::ui::objectIcon(QStringLiteral("document"), false));
            if (!firstEntryItem)
                firstEntryItem = parent;
        }
    }

    ldapTree_->expandToDepth(2);
    if (firstEntryItem) {
        ldapTree_->setCurrentItem(firstEntryItem);
    }
    updateLdapActionStates();
}

void InfraBrowserPane::onLdapTreeSelectionChanged() {
    const auto items = ldapTree_->selectedItems();
    if (items.isEmpty()) {
        ldapAttrModel_->clear();
        ldapEntryTitle_->setText(QStringLiteral("条目属性"));
        updateLdapActionStates();
        return;
    }

    QTreeWidgetItem *item = items.first();
    const int entryIdx = item->data(0, Qt::UserRole).toInt();
    if (entryIdx < 0 || entryIdx >= ldapEntries_.size()) {
        ldapAttrModel_->clear();
        ldapEntryTitle_->setText(item->data(0, Qt::UserRole + 1).toString());
        updateLdapActionStates();
        return;
    }

    const auto &entry = ldapEntries_.at(entryIdx);
    ldapAttrModel_->setEntry(&entry);
    ldapEntryTitle_->setText(entry.dn);
    updateLdapActionStates();
}

void InfraBrowserPane::copyLdapEntryDetails() {
    QApplication::clipboard()->setText(ldapAttrModel_->formatAllText());
    ldapStatusLabel_->setText(QStringLiteral("已复制条目属性到剪贴板"));
}

void InfraBrowserPane::updateLdapActionStates() {
    const bool busy = ldapBusy_;
    ldapUrlInput_->setEnabled(!busy);
    ldapBaseDnInput_->setEnabled(!busy);
    ldapBindDnInput_->setEnabled(!busy);
    ldapFilterInput_->setEnabled(!busy);
    ldapStartTlsCheck_->setEnabled(!busy);
    ldapMaskSecretsCheck_->setEnabled(!busy);
    ldapSearchBtn_->setEnabled(!busy);
    ldapStopBtn_->setEnabled(busy);
    ldapCopyBtn_->setEnabled(ldapAttrModel_ && ldapAttrModel_->rowCount() > 0);
    if (ldapNewBtn_) ldapNewBtn_->setEnabled(!busy);
    if (ldapEditBtn_) {
        const auto sel = ldapTree_->selectedItems();
        const bool hasEntry = !sel.isEmpty() && sel.first()->data(0, Qt::UserRole).toInt() >= 0;
        ldapEditBtn_->setEnabled(!busy && hasEntry);
    }
}

void InfraBrowserPane::launchProcessTask(const QString &program,
                                         const QStringList &args,
                                         const QProcessEnvironment &env,
                                         std::shared_ptr<std::atomic_bool> cancel,
                                         std::function<void(CommandOutput)> onFinished) {
    struct ProcessState {
        CommandOutput out;
        QByteArray stderrBytes;
        bool stdoutTruncated = false;
        bool stderrTruncated = false;
        bool completed = false;
        std::function<void(CommandOutput)> callback;
    };

    auto state = std::make_shared<ProcessState>();
    state->out.started = true;
    state->callback = std::move(onFinished);

    auto *process = new QProcess(this);
    process->setProcessEnvironment(env);
    process->setStandardInputFile(QProcess::nullDevice());

    auto *timeoutTimer = new QTimer(process);
    timeoutTimer->setSingleShot(true);
    timeoutTimer->setInterval(kCommandTimeoutMs);

    QPointer<InfraBrowserPane> guard(this);
    QPointer<QProcess> procGuard(process);
    activeProcesses_.push_back(ProcessHandle{cancel, procGuard});

    const auto detachHandle = [guard, procGuard]() {
        if (!guard)
            return;
        for (auto it = guard->activeProcesses_.begin(); it != guard->activeProcesses_.end();) {
            if (!it->process || it->process == procGuard) {
                it = guard->activeProcesses_.erase(it);
            } else {
                ++it;
            }
        }
    };

    const auto drainPipes = [process, state]() {
        if (!process)
            return;
        appendBoundedBytes(state->out.stdoutBytes, process->readAllStandardOutput(),
                           quesail::kMaxInfraCommandOutputBytes, &state->stdoutTruncated);
        appendBoundedBytes(state->stderrBytes, process->readAllStandardError(),
                           quesail::kMaxInfraCommandErrorBytes, &state->stderrTruncated);
        if (state->stdoutTruncated && !state->out.outputTruncated) {
            state->out.outputTruncated = true;
            if (process->state() != QProcess::NotRunning)
                process->kill();
        }
    };

    const auto completeOnce = [guard, process, timeoutTimer, state, cancel, detachHandle](
                                  bool finishedSignal, int exitCode, QProcess::ExitStatus exitStatus,
                                  QProcess::ProcessError procError) {
        if (state->completed)
            return;
        if (!finishedSignal && procError != QProcess::FailedToStart)
            return;
        state->completed = true;
        timeoutTimer->stop();
        detachHandle();

        if (!finishedSignal) {
            state->out.started = false;
            state->out.errorText = quesail::trText(QStringLiteral("无法启动 %1，请确认已安装并位于 PATH 中（%2）"))
                                       .arg(process->program(), process->errorString());
        } else {
            appendBoundedBytes(state->out.stdoutBytes, process->readAllStandardOutput(),
                               quesail::kMaxInfraCommandOutputBytes, &state->stdoutTruncated);
            appendBoundedBytes(state->stderrBytes, process->readAllStandardError(),
                               quesail::kMaxInfraCommandErrorBytes, &state->stderrTruncated);
            if (cancel && cancel->load())
                state->out.cancelled = true;
            state->out.outputTruncated = state->out.outputTruncated || state->stdoutTruncated;
            state->out.stderrText = QString::fromUtf8(state->stderrBytes);
            if (!state->out.cancelled && !state->out.timedOut)
                state->out.exitCode = exitStatus == QProcess::NormalExit ? exitCode : -1;
        }

        process->deleteLater();
        if (guard && state->callback) {
            auto cb = std::move(state->callback);
            cb(std::move(state->out));
        }
    };

    connect(process, &QProcess::readyReadStandardOutput, process, drainPipes);
    connect(process, &QProcess::readyReadStandardError, process, drainPipes);
    connect(timeoutTimer, &QTimer::timeout, process, [process, state, program]() {
        if (state->completed)
            return;
        state->out.timedOut = true;
        state->out.errorText = quesail::trText(QStringLiteral("%1 执行超时（超过 30 秒）")).arg(program);
        if (process->state() != QProcess::NotRunning)
            process->kill();
    });
    connect(process, &QProcess::errorOccurred, process, [completeOnce](QProcess::ProcessError error) {
        completeOnce(false, -1, QProcess::CrashExit, error);
    });
    connect(process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), process,
            [completeOnce](int code, QProcess::ExitStatus status) {
                completeOnce(true, code, status, QProcess::UnknownError);
            });

    timeoutTimer->start();
    process->start(program, args);
}

void InfraBrowserPane::cancelTrackedProcesses(const std::shared_ptr<std::atomic_bool> &cancel) {
    if (cancel)
        cancel->store(true);
    for (auto it = activeProcesses_.begin(); it != activeProcesses_.end();) {
        if (!it->process) {
            it = activeProcesses_.erase(it);
            continue;
        }
        if (it->cancel == cancel && it->process->state() != QProcess::NotRunning) {
            it->process->kill();
        }
        ++it;
    }
}

void InfraBrowserPane::stopAllProcesses() {
    for (auto &handle : activeProcesses_) {
        if (handle.cancel)
            handle.cancel->store(true);
        QProcess *proc = handle.process;
        if (!proc)
            continue;
        proc->disconnect();
        proc->setParent(nullptr);
        if (proc->state() == QProcess::NotRunning) {
            proc->deleteLater();
        } else {
            QObject::connect(proc, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
                             proc, &QObject::deleteLater);
            proc->kill();
            QTimer::singleShot(2000, proc, &QObject::deleteLater);
        }
    }
    activeProcesses_.clear();
}

namespace {
K8sOpTarget makeK8sTarget(const QString &kubeconfig, const QString &ctx, const QString &ns,
                          const std::optional<quesail::ConnectionProfile> &profile,
                          const quesail::KubeResourceItem *item) {
    K8sOpTarget t;
    t.kubeconfigPath = kubeconfig;
    t.context = ctx;
    t.ns = (item && !item->ns.isEmpty()) ? item->ns : ns;
    if (item) {
        t.kind = item->kind;
        t.name = item->name;
    }
    if (profile && profile->driver == quesail::DatabaseKind::Kubernetes) {
        const QString host = profile->host.trimmed();
        if (!host.isEmpty()) {
            t.serverUrl = host.contains(QStringLiteral("://"))
                              ? host
                              : QStringLiteral("%1://%2:%3")
                                    .arg(profile->tls ? QStringLiteral("https") : QStringLiteral("http"), host)
                                    .arg(profile->port > 0 ? profile->port : 6443);
        }
        t.insecureSkipTlsVerify = profile->kubernetes.insecureSkipTlsVerify;
        t.bearerToken = profile->password;
    }
    return t;
}
} // namespace

void InfraBrowserPane::openK8sLogsDialog() {
    const int row = kubeTable_->currentIndex().row();
    if (row < 0 || row >= kubeResources_.size()) return;
    auto *dlg = new K8sLogsDialog(
        makeK8sTarget(resolvedKubeconfigPath(), kubeContextSelect_->currentData().toString(),
                      kubeNamespaceInput_->text().trimmed(), boundProfile_, &kubeResources_.at(row)),
        this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->show();
}

void InfraBrowserPane::openK8sYamlDialog() {
    const int row = kubeTable_->currentIndex().row();
    if (row < 0 || row >= kubeResources_.size()) return;
    auto *dlg = new K8sYamlDialog(
        makeK8sTarget(resolvedKubeconfigPath(), kubeContextSelect_->currentData().toString(),
                      kubeNamespaceInput_->text().trimmed(), boundProfile_, &kubeResources_.at(row)),
        this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->show();
    dlg->loadYaml();
}

void InfraBrowserPane::openK8sEventsDialog() {
    const int row = kubeTable_->currentIndex().row();
    const quesail::KubeResourceItem *item = (row >= 0 && row < kubeResources_.size()) ? &kubeResources_.at(row) : nullptr;
    auto *dlg = new K8sEventsDialog(
        makeK8sTarget(resolvedKubeconfigPath(), kubeContextSelect_->currentData().toString(),
                      kubeNamespaceInput_->text().trimmed(), boundProfile_, item),
        this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->show();
    dlg->refreshEvents();
}

void InfraBrowserPane::openK8sPortForwardDialog() {
    const int row = kubeTable_->currentIndex().row();
    const quesail::KubeResourceItem *item = (row >= 0 && row < kubeResources_.size()) ? &kubeResources_.at(row) : nullptr;
    auto *dlg = new K8sPortForwardDialog(
        makeK8sTarget(resolvedKubeconfigPath(), kubeContextSelect_->currentData().toString(),
                      kubeNamespaceInput_->text().trimmed(), boundProfile_, item),
        this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->show();
}

void InfraBrowserPane::openK8sExecDialog() {
    const int row = kubeTable_->currentIndex().row();
    if (row < 0 || row >= kubeResources_.size()) return;
    auto *dlg = new K8sExecDialog(
        makeK8sTarget(resolvedKubeconfigPath(), kubeContextSelect_->currentData().toString(),
                      kubeNamespaceInput_->text().trimmed(), boundProfile_, &kubeResources_.at(row)),
        this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->show();
}

void InfraBrowserPane::openLdapEditDialog(bool createNew) {
    LdapOpTarget target;
    target.spec.url = ldapUrlInput_->text().trimmed();
    target.spec.baseDn = ldapBaseDnInput_->text().trimmed();
    target.spec.bindDn = ldapBindDnInput_->text().trimmed();
    target.spec.startTls = ldapStartTlsCheck_->isChecked();
    if (boundProfile_ && boundProfile_->driver == quesail::DatabaseKind::Ldap)
        target.bindPassword = boundProfile_->password;

    quesail::LdapEntry initial;
    if (!createNew) {
        const auto items = ldapTree_->selectedItems();
        if (items.isEmpty()) return;
        const int idx = items.first()->data(0, Qt::UserRole).toInt();
        if (idx < 0 || idx >= ldapEntries_.size()) return;
        initial = ldapEntries_.at(idx);
    } else {
        initial.dn = target.spec.baseDn.isEmpty() ? QString() : QStringLiteral("uid=newuser,%1").arg(target.spec.baseDn);
    }

    auto *dlg = new LdapEntryEditDialog(
        target, createNew ? LdapEntryEditDialog::Mode::Create : LdapEntryEditDialog::Mode::Edit, initial, this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    connect(dlg, &LdapEntryEditDialog::directoryChanged, this, &InfraBrowserPane::executeLdapSearch);
    dlg->show();
}
