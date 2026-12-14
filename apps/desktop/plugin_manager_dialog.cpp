#include "plugin_manager_dialog.hpp"
#include "quesail/i18n.hpp"

#include "components.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"

#include <QAbstractItemView>
#include <QAbstractTableModel>
#include <QApplication>
#include <QClipboard>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QPlainTextEdit>
#include <QRunnable>
#include <QSplitter>
#include <QTableView>
#include <QThreadPool>
#include <QVBoxLayout>
#include <utility>

namespace {

constexpr qint64 kMaxUiManifestBytes = 2 * 1024 * 1024;

template <typename Fn>
class AsyncTask final : public QRunnable {
public:
    explicit AsyncTask(Fn fn) : fn_(std::move(fn)) { setAutoDelete(true); }
    void run() override { fn_(); }

private:
    Fn fn_;
};

template <typename Fn>
void runWorkerTask(Fn &&fn) {
    QThreadPool::globalInstance()->start(new AsyncTask<std::decay_t<Fn>>(std::forward<Fn>(fn)));
}

bool isHex64Bytes(const QString &hex) {
    const QString trimmed = hex.trimmed();
    if (trimmed.size() != 128)
        return false;
    for (const QChar ch : trimmed) {
        const ushort c = ch.unicode();
        const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!ok)
            return false;
    }
    return true;
}

QString signatureStatusText(const quesail::PluginManifest &m) {
    const QString sig = m.ed25519SignatureHex.trimmed();
    if (!sig.isEmpty())
        return isHex64Bytes(sig) ? QStringLiteral("已签名 (Ed25519)") : QStringLiteral("签名格式无效");
    if (!m.packageSha256.trimmed().isEmpty())
        return QStringLiteral("仅 SHA-256");
    return QStringLiteral("未签名");
}

QString formatExtensionPoints(const QVector<quesail::PluginExtensionPoint> &points) {
    if (points.isEmpty())
        return QStringLiteral("-");
    QStringList labels;
    labels.reserve(points.size());
    for (const auto point : points)
        labels.append(quesail::pluginExtensionPointLabel(point));
    return labels.join(QStringLiteral("、"));
}

QString buildSdkSpecificationText() {
    return quesail::trText(QStringLiteral(
               "Quesail 进程外插件 SDK 规范（JSON-RPC 2.0 / stdio）\n"
               "================================================\n"
               "宿主 API 版本: %1\n"
               "通信传输: 独立子进程 stdin / stdout 换行分隔 JSON-RPC 2.0 帧（禁止不可信 Shell 执行）\n\n"
               "1. 包清单 manifest.json 示例:\n"
               "{\n"
               "  \"id\": \"com.example.custom-export\",\n"
               "  \"name\": \"示例导出插件\",\n"
               "  \"version\": \"1.0.0\",\n"
               "  \"author\": \"Quesail SDK\",\n"
               "  \"description\": \"进程外扩展插件\",\n"
               "  \"apiVersion\": %1,\n"
               "  \"executableRelPath\": \"bin/plugin-worker\",\n"
               "  \"arguments\": [\"--stdio\"],\n"
               "  \"extensionPoints\": [\"exportFormat\"],\n"
               "  \"packageSha256\": \"<可执行文件 64 位 SHA-256 十六进制>\",\n"
               "  \"ed25519SignatureHex\": \"<可选 128 位 Ed25519 十六进制签名>\",\n"
               "  \"enabled\": true\n"
               "}\n\n"
               "2. 可用扩展点键名 (extensionPoints):\n"
               "  - dataSourceDriver : 数据源驱动\n"
               "  - cellRenderer     : 单元格渲染器\n"
               "  - exportFormat     : 导出格式\n"
               "  - workspaceTool    : 工作区工具\n"
               "  - aiTool           : AI 工具\n\n"
               "3. 安全校验要求:\n"
               "  - executableRelPath 必须为插件包内相对路径，禁止绝对路径、.. 目录穿越与越界符号链接。\n"
               "  - 宿主使用 QCryptographicHash::Sha256 校验可执行文件完整性。\n"
               "  - 若提供 ed25519SignatureHex，必须为 64 字节（128 位十六进制）签名。\n\n"
               "4. JSON-RPC 2.0 请求帧（每条一行，以 \\n 结尾）:\n"
               "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"plugin.handshake\",\"params\":{\"hostApiVersion\":%1}}\n\n"
               "5. JSON-RPC 2.0 成功响应帧:\n"
               "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"name\":\"示例导出插件\",\"capabilities\":[\"exportFormat\"]}}\n\n"
               "6. JSON-RPC 2.0 错误响应帧:\n"
               "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":-32601,\"message\":\"Method not found\"}}"))
        .arg(quesail::pluginHostApiVersion);
}

QString formatPluginDetails(const quesail::PluginManifest &m) {
    QStringList epLines;
    for (const auto point : m.extensionPoints) {
        epLines.append(QStringLiteral("%1 (%2)")
                           .arg(quesail::pluginExtensionPointLabel(point), quesail::pluginExtensionPointKey(point)));
    }
    const QString argsText = m.arguments.isEmpty() ? QStringLiteral("(无)") : m.arguments.join(QLatin1Char(' '));
    const QString shaText = m.packageSha256.isEmpty() ? QStringLiteral("(未提供)") : m.packageSha256;
    const QString sigText =
        m.ed25519SignatureHex.isEmpty() ? QStringLiteral("(未签名)") : m.ed25519SignatureHex;

    return quesail::trText(QStringLiteral(
               "插件 ID: %1\n"
               "名称: %2\n"
               "版本: %3\n"
               "作者: %4\n"
               "API 版本: %5\n"
               "启用状态: %6\n"
               "扩展点: %7\n"
               "可执行相对路径: %8\n"
               "启动参数: %9\n"
               "包 SHA-256: %10\n"
               "签名状态: %11\n"
               "Ed25519 签名: %12\n\n"
               "说明:\n%13"))
        .arg(m.id,
             m.name,
             m.version.isEmpty() ? QStringLiteral("-") : m.version,
             m.author.isEmpty() ? QStringLiteral("-") : m.author,
             QString::number(m.apiVersion),
             m.enabled ? QStringLiteral("已启用") : QStringLiteral("已停用"),
             epLines.isEmpty() ? QStringLiteral("-") : epLines.join(QStringLiteral(", ")),
             m.executableRelPath,
             argsText,
             shaText,
             signatureStatusText(m),
             sigText,
             m.description.isEmpty() ? QStringLiteral("(无描述)") : m.description);
}

} // namespace

class PluginManagerDialog::PluginTableModel final : public QAbstractTableModel {
public:
    explicit PluginTableModel(const QVector<quesail::PluginManifest> *items, QObject *parent = nullptr)
        : QAbstractTableModel(parent), items_(items) {}

    void resetAll() {
        beginResetModel();
        endResetModel();
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return (parent.isValid() || !items_) ? 0 : items_->size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 6;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0:
            return QStringLiteral("ID");
        case 1:
            return quesail::trText(QStringLiteral("名称"));
        case 2:
            return quesail::trText(QStringLiteral("版本"));
        case 3:
            return quesail::trText(QStringLiteral("扩展点"));
        case 4:
            return quesail::trText(QStringLiteral("签名状态"));
        case 5:
            return quesail::trText(QStringLiteral("启用状态"));
        default:
            return {};
        }
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        if (!items_ || !index.isValid() || index.row() < 0 || index.row() >= items_->size())
            return {};
        const auto &m = items_->at(index.row());

        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case 0:
                return m.id;
            case 1:
                return m.name;
            case 2:
                return m.version.isEmpty() ? QStringLiteral("-") : m.version;
            case 3:
                return formatExtensionPoints(m.extensionPoints);
            case 4:
                return signatureStatusText(m);
            case 5:
                return m.enabled ? QStringLiteral("已启用") : QStringLiteral("已停用");
            default:
                return {};
            }
        }

        if (role == Qt::ForegroundRole) {
            const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
            if (index.column() == 4) {
                if (!m.ed25519SignatureHex.trimmed().isEmpty()) {
                    return QColor(isHex64Bytes(m.ed25519SignatureHex) ? p.success : p.danger);
                }
                return QColor(p.textSecondary);
            }
            if (index.column() == 5) {
                return QColor(m.enabled ? p.success : p.textMuted);
            }
        }

        return {};
    }

private:
    const QVector<quesail::PluginManifest> *items_ = nullptr;
};

struct PluginManagerDialog::CallbackBridge {
    QMutex mutex;
    PluginManagerDialog *target = nullptr;
};

namespace {

template <typename Fn>
void invokeOnDialog(const std::shared_ptr<PluginManagerDialog::CallbackBridge> &bridge, Fn &&fn) {
    QMutexLocker locker(&bridge->mutex);
    if (!bridge->target)
        return;
    QMetaObject::invokeMethod(
        bridge->target,
        [bridge, callback = std::forward<Fn>(fn)]() mutable {
            PluginManagerDialog *self = nullptr;
            {
                QMutexLocker inner(&bridge->mutex);
                self = bridge->target;
            }
            if (self)
                callback(self);
        },
        Qt::QueuedConnection);
}

} // namespace

PluginManagerDialog::PluginManagerDialog(const QString &registryPath, QWidget *parent)
    : QDialog(parent),
      registryPath_(registryPath),
      bridge_(std::make_shared<CallbackBridge>()) {
    bridge_->target = this;
    setObjectName(QStringLiteral("pluginManagerDialog"));
    setWindowTitle(QStringLiteral("扩展插件管理"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    resize(960, 680);
    setMinimumSize(780, 540);
    quesail::ui::applyTheme(this);

    const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(12);

    // Header summary card
    auto *headerCard = new QFrame(this);
    headerCard->setObjectName(QStringLiteral("pluginHeaderCard"));
    quesail::ui::styleCardPanel(headerCard, quesail::ui::currentThemeMode());
    auto *headerLayout = new QVBoxLayout(headerCard);
    headerLayout->setContentsMargins(14, 10, 14, 10);
    headerLayout->setSpacing(6);

    auto *headerTop = new QHBoxLayout;
    headerTop->setSpacing(10);
    auto *titleLabel = new QLabel(QStringLiteral("进程外签名插件目录与 SDK"), headerCard);
    titleLabel->setStyleSheet(QStringLiteral("font-size:14px; font-weight:600; color:%1; background:transparent; border:0;")
                                  .arg(p.textPrimary));
    summaryBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("已安装 0 个"), QStringLiteral("default"), headerCard);
    summaryBadge_->setObjectName(QStringLiteral("pluginSummaryBadge"));
    headerTop->addWidget(titleLabel);
    headerTop->addWidget(summaryBadge_);
    headerTop->addStretch();

    auto *subtitle = new QLabel(
        QStringLiteral("插件以独立进程通过 JSON-RPC 2.0（stdio）与宿主通信，导入时自动校验清单、API 兼容性、路径安全及 SHA-256 摘要。"),
        headerCard);
    subtitle->setWordWrap(true);
    subtitle->setStyleSheet(QStringLiteral("color:%1; background:transparent; border:0;").arg(p.textSecondary));

    headerLayout->addLayout(headerTop);
    headerLayout->addWidget(subtitle);
    root->addWidget(headerCard);

    // Action toolbar
    auto *toolbar = new QHBoxLayout;
    toolbar->setSpacing(6);
    importBtn_ = new quesail::ui::Button(QStringLiteral("导入插件包"), QStringLiteral("importPluginPackage"),
                                         quesail::ui::QuickActionIcon::Import, this);
    toggleBtn_ = new quesail::ui::Button(QStringLiteral("启用/停用"), QStringLiteral("togglePluginEnabled"),
                                         quesail::ui::QuickActionIcon::Check, this);
    removeBtn_ = new quesail::ui::Button(QStringLiteral("移除"), QStringLiteral("removePlugin"),
                                         quesail::ui::QuickActionIcon::Remove, this);
    refreshBtn_ = new quesail::ui::Button(QStringLiteral("刷新"), QStringLiteral("refreshPlugins"),
                                          quesail::ui::QuickActionIcon::Refresh, this);

    statusLabel_ = new QLabel(this);
    statusLabel_->setObjectName(QStringLiteral("pluginStatusLabel"));
    statusLabel_->setStyleSheet(QStringLiteral("color:%1; font-size:11px;").arg(p.textSecondary));

    toolbar->addWidget(importBtn_);
    toolbar->addWidget(toggleBtn_);
    toolbar->addWidget(removeBtn_);
    toolbar->addWidget(refreshBtn_);
    toolbar->addStretch();
    toolbar->addWidget(statusLabel_);
    root->addLayout(toolbar);

    // Main vertical splitter: table on top, details + SDK spec below
    auto *mainSplitter = new QSplitter(Qt::Vertical, this);
    mainSplitter->setChildrenCollapsible(false);

    pluginsModel_ = new PluginTableModel(&plugins_, this);
    pluginsTable_ = new QTableView(mainSplitter);
    pluginsTable_->setObjectName(QStringLiteral("installedPluginsTable"));
    pluginsTable_->setModel(pluginsModel_);
    pluginsTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    pluginsTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    pluginsTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    pluginsTable_->setAlternatingRowColors(true);
    pluginsTable_->verticalHeader()->hide();
    pluginsTable_->horizontalHeader()->setStretchLastSection(false);
    pluginsTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Interactive);
    pluginsTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Interactive);
    pluginsTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    pluginsTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    pluginsTable_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    pluginsTable_->horizontalHeader()->setSectionResizeMode(5, QHeaderView::ResizeToContents);
    pluginsTable_->setColumnWidth(0, 170);
    pluginsTable_->setColumnWidth(1, 160);
    pluginsTable_->setMinimumHeight(190);
    mainSplitter->addWidget(pluginsTable_);

    auto *bottomSplitter = new QSplitter(Qt::Horizontal, mainSplitter);
    bottomSplitter->setChildrenCollapsible(false);

    // Left: plugin detail card
    auto *detailCard = new QFrame(bottomSplitter);
    detailCard->setObjectName(QStringLiteral("pluginDetailCard"));
    quesail::ui::styleCardPanel(detailCard, quesail::ui::currentThemeMode());
    auto *detailLayout = new QVBoxLayout(detailCard);
    detailLayout->setContentsMargins(12, 10, 12, 10);
    detailLayout->setSpacing(6);

    auto *detailTitle = new QLabel(QStringLiteral("插件详情"), detailCard);
    detailTitle->setStyleSheet(QStringLiteral("font-weight:600; color:%1; background:transparent; border:0;").arg(p.textPrimary));
    detailLayout->addWidget(detailTitle);

    detailViewer_ = new QPlainTextEdit(detailCard);
    detailViewer_->setObjectName(QStringLiteral("pluginDetailViewer"));
    detailViewer_->setReadOnly(true);
    detailViewer_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    detailLayout->addWidget(detailViewer_, 1);
    bottomSplitter->addWidget(detailCard);

    // Right: JSON-RPC 2.0 SDK spec card
    auto *specCard = new QFrame(bottomSplitter);
    specCard->setObjectName(QStringLiteral("pluginSdkSpecCard"));
    quesail::ui::styleCardPanel(specCard, quesail::ui::currentThemeMode());
    auto *specLayout = new QVBoxLayout(specCard);
    specLayout->setContentsMargins(12, 10, 12, 10);
    specLayout->setSpacing(6);

    auto *specHeader = new QHBoxLayout;
    auto *specTitle = new QLabel(QStringLiteral("JSON-RPC 2.0 SDK 规范"), specCard);
    specTitle->setStyleSheet(QStringLiteral("font-weight:600; color:%1; background:transparent; border:0;").arg(p.textPrimary));
    copySpecBtn_ = new quesail::ui::Button(QStringLiteral("复制规范"), QStringLiteral("copyPluginSdkSpec"),
                                           quesail::ui::QuickActionIcon::Copy, specCard);
    specHeader->addWidget(specTitle);
    specHeader->addStretch();
    specHeader->addWidget(copySpecBtn_);
    specLayout->addLayout(specHeader);

    sdkSpecViewer_ = new QPlainTextEdit(specCard);
    sdkSpecViewer_->setObjectName(QStringLiteral("pluginSdkSpecViewer"));
    sdkSpecViewer_->setReadOnly(true);
    sdkSpecViewer_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    sdkSpecViewer_->setPlainText(buildSdkSpecificationText());
    specLayout->addWidget(sdkSpecViewer_, 1);
    bottomSplitter->addWidget(specCard);

    bottomSplitter->setStretchFactor(0, 5);
    bottomSplitter->setStretchFactor(1, 5);
    mainSplitter->addWidget(bottomSplitter);
    mainSplitter->setStretchFactor(0, 4);
    mainSplitter->setStretchFactor(1, 5);
    root->addWidget(mainSplitter, 1);

    // Footer
    auto *footer = new QHBoxLayout;
    footer->addStretch();
    closeBtn_ = new quesail::ui::PushButton(QStringLiteral("关闭"), this);
    closeBtn_->setObjectName(QStringLiteral("closePluginManagerDialog"));
    footer->addWidget(closeBtn_);
    root->addLayout(footer);

    // Connections
    connect(importBtn_, &QToolButton::clicked, this, &PluginManagerDialog::importPluginPackage);
    connect(toggleBtn_, &QToolButton::clicked, this, &PluginManagerDialog::toggleSelectedPlugin);
    connect(removeBtn_, &QToolButton::clicked, this, &PluginManagerDialog::removeSelectedPlugin);
    connect(refreshBtn_, &QToolButton::clicked, this, &PluginManagerDialog::refreshPlugins);
    connect(copySpecBtn_, &QToolButton::clicked, this, &PluginManagerDialog::copySdkSpec);
    connect(closeBtn_, &QPushButton::clicked, this, &QDialog::reject);
    connect(pluginsTable_->selectionModel(), &QItemSelectionModel::selectionChanged,
            this, &PluginManagerDialog::updateSelectionDetails);

    updateSelectionDetails();
    updateSummaryBadge();
    refreshPlugins();
}

PluginManagerDialog::~PluginManagerDialog() {
    if (bridge_) {
        QMutexLocker locker(&bridge_->mutex);
        bridge_->target = nullptr;
    }
}

const QVector<quesail::PluginManifest> &PluginManagerDialog::installedPlugins() const {
    return plugins_;
}

int PluginManagerDialog::selectedRow() const {
    if (!pluginsTable_ || !pluginsTable_->selectionModel())
        return -1;
    const QModelIndexList rows = pluginsTable_->selectionModel()->selectedRows();
    if (rows.isEmpty())
        return -1;
    const int row = rows.first().row();
    return (row >= 0 && row < plugins_.size()) ? row : -1;
}

void PluginManagerDialog::selectPluginById(const QString &pluginId) {
    if (pluginId.isEmpty() || !pluginsTable_)
        return;
    for (int i = 0; i < plugins_.size(); ++i) {
        if (plugins_.at(i).id == pluginId) {
            pluginsTable_->selectRow(i);
            return;
        }
    }
}

void PluginManagerDialog::setBusy(bool busy, const QString &statusText) {
    busy_ = busy;
    if (importBtn_)
        importBtn_->setEnabled(!busy);
    if (refreshBtn_)
        refreshBtn_->setEnabled(!busy);
    if (statusLabel_)
        statusLabel_->setText(statusText);
    updateSelectionDetails();
}

void PluginManagerDialog::updateSummaryBadge() {
    if (!summaryBadge_)
        return;
    int enabledCount = 0;
    for (const auto &m : plugins_) {
        if (m.enabled)
            ++enabledCount;
    }
    summaryBadge_->setText(quesail::trText(QStringLiteral("已安装 %1 个（已启用 %2 个）")).arg(plugins_.size()).arg(enabledCount));
}

void PluginManagerDialog::updateSelectionDetails() {
    const int row = selectedRow();
    const bool hasSelection = row >= 0 && row < plugins_.size();
    if (toggleBtn_)
        toggleBtn_->setEnabled(!busy_ && hasSelection);
    if (removeBtn_)
        removeBtn_->setEnabled(!busy_ && hasSelection);

    if (!detailViewer_)
        return;
    if (!hasSelection) {
        detailViewer_->setPlainText(
            QStringLiteral("请选择一个已安装插件以查看其清单与安全校验详情，或点击「导入插件包」添加新插件。"));
        return;
    }
    detailViewer_->setPlainText(formatPluginDetails(plugins_.at(row)));
}

void PluginManagerDialog::refreshPlugins() {
    if (busy_)
        return;

    const QString prevSelectedId = selectedRow() >= 0 ? plugins_.at(selectedRow()).id : QString();
    setBusy(true, QStringLiteral("正在加载插件目录"));

    const auto bridge = bridge_;
    const QString path = registryPath_;

    runWorkerTask([bridge, path, prevSelectedId]() {
        QVector<quesail::PluginManifest> loaded;
        QString error;
        const bool ok = quesail::loadInstalledPlugins(path, loaded, &error);

        invokeOnDialog(bridge, [ok, loaded = std::move(loaded), error, prevSelectedId](PluginManagerDialog *self) {
            self->setBusy(false);
            if (!ok) {
                quesail::ui::MessageDialog::warning(self, QStringLiteral("加载插件目录失败"), error);
                return;
            }
            self->plugins_ = loaded;
            self->pluginsModel_->resetAll();
            if (!prevSelectedId.isEmpty())
                self->selectPluginById(prevSelectedId);
            else if (!self->plugins_.isEmpty())
                self->pluginsTable_->selectRow(0);
            self->updateSummaryBadge();
            self->updateSelectionDetails();
        });
    });
}

void PluginManagerDialog::persistPlugins(const QVector<quesail::PluginManifest> &nextPlugins,
                                         const QString &selectPluginId) {
    if (busy_)
        return;
    setBusy(true, QStringLiteral("正在保存插件注册表"));

    const auto bridge = bridge_;
    const QString path = registryPath_;

    runWorkerTask([bridge, path, nextPlugins, selectPluginId]() {
        QString error;
        const bool ok = quesail::saveInstalledPlugins(path, nextPlugins, &error);

        invokeOnDialog(bridge, [ok, nextPlugins, selectPluginId, error](PluginManagerDialog *self) {
            self->setBusy(false);
            if (!ok) {
                quesail::ui::MessageDialog::warning(self, QStringLiteral("保存插件配置失败"), error);
                return;
            }
            self->plugins_ = nextPlugins;
            self->pluginsModel_->resetAll();
            if (!selectPluginId.isEmpty())
                self->selectPluginById(selectPluginId);
            else if (!self->plugins_.isEmpty())
                self->pluginsTable_->selectRow(0);
            self->updateSummaryBadge();
            self->updateSelectionDetails();
        });
    });
}

void PluginManagerDialog::importPluginPackage() {
    if (busy_)
        return;

    const QString dirPath = QFileDialog::getExistingDirectory(
        this, QStringLiteral("选择插件包目录"), quesail::ui::defaultOpenDirectory(this));
    if (dirPath.isEmpty())
        return;

    setBusy(true, QStringLiteral("正在校验插件包"));

    const auto bridge = bridge_;

    runWorkerTask([bridge, dirPath]() {
        const quesail::PluginVerificationResult verify = quesail::verifyPluginPackage(dirPath, false);
        quesail::PluginManifest manifest;
        QString manifestError;

        if (verify.valid) {
            const QString manifestPath = QDir(dirPath).filePath(QStringLiteral("manifest.json"));
            const QFileInfo info(manifestPath);
            if (!info.exists() || !info.isFile() || info.size() > kMaxUiManifestBytes) {
                manifestError = QStringLiteral("无法读取有效的 manifest.json");
            } else {
                QFile file(manifestPath);
                if (!file.open(QIODevice::ReadOnly)) {
                    manifestError = file.errorString();
                } else {
                    manifest = quesail::parsePluginManifest(file.readAll(), &manifestError);
                }
            }
        }

        invokeOnDialog(bridge, [verify, manifest, manifestError](PluginManagerDialog *self) {
            self->setBusy(false);
            if (!verify.valid) {
                quesail::ui::MessageDialog::warning(self, QStringLiteral("插件包校验未通过"), verify.error);
                return;
            }
            if (!manifestError.isEmpty()) {
                quesail::ui::MessageDialog::warning(self, QStringLiteral("读取插件清单失败"), manifestError);
                return;
            }

            QVector<quesail::PluginManifest> next = self->plugins_;
            int existingIndex = -1;
            for (int i = 0; i < next.size(); ++i) {
                if (next.at(i).id == manifest.id) {
                    existingIndex = i;
                    break;
                }
            }

            if (existingIndex >= 0) {
                const auto answer = quesail::ui::MessageDialog::question(
                    self, QStringLiteral("更新已安装插件"),
                    quesail::trText(QStringLiteral("插件「%1」已存在，是否使用新导入的版本替换？")).arg(manifest.id));
                if (answer != QMessageBox::Yes)
                    return;
                next[existingIndex] = manifest;
            } else {
                next.append(manifest);
            }

            self->persistPlugins(next, manifest.id);
        });
    });
}

void PluginManagerDialog::toggleSelectedPlugin() {
    if (busy_)
        return;
    const int row = selectedRow();
    if (row < 0 || row >= plugins_.size())
        return;

    QVector<quesail::PluginManifest> next = plugins_;
    next[row].enabled = !next[row].enabled;
    const QString selectedId = next[row].id;
    persistPlugins(next, selectedId);
}

void PluginManagerDialog::removeSelectedPlugin() {
    if (busy_)
        return;
    const int row = selectedRow();
    if (row < 0 || row >= plugins_.size())
        return;

    const auto &target = plugins_.at(row);
    const auto answer = quesail::ui::MessageDialog::question(
        this, QStringLiteral("移除插件"),
        quesail::trText(QStringLiteral("确认从已安装列表中移除插件「%1」（%2）？")).arg(target.name, target.id));
    if (answer != QMessageBox::Yes)
        return;

    QVector<quesail::PluginManifest> next = plugins_;
    next.removeAt(row);
    QString nextSelectId;
    if (!next.isEmpty()) {
        const int nextIndex = qMin(row, next.size() - 1);
        nextSelectId = next.at(nextIndex).id;
    }
    persistPlugins(next, nextSelectId);
}

void PluginManagerDialog::copySdkSpec() {
    if (sdkSpecViewer_)
        QApplication::clipboard()->setText(sdkSpecViewer_->toPlainText());
}
