#pragma once
#include "popup_surface.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database_types.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "quick_action_icons.hpp"
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFile>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHash>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProxyStyle>
#include <QPushButton>
#include <QRadioButton>
#include <QResizeEvent>
#include <QScreen>
#include <QShowEvent>
#include <QSpinBox>
#include <QStyleFactory>
#include <QStyleOption>
#include <QStyledItemDelegate>
#include <QStyleHints>
#include <QTabBar>
#include <QTabWidget>
#include <QHeaderView>
#include <QTableView>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <functional>
#include <utility>
#include <vector>
class QSortFilterProxyModel;
class QStandardItemModel;

// Native Qt controls, central theme and consistent defaults. No browser runtime.
namespace quesail::ui {
// Non-activating hint placement shared by editor completion and diagnostics.
// Keep the entire caret line clear, including when Qt flips a popup upwards.
inline bool placeEditorHint(QWidget *hint, const QRect &caret, int gap) {
    auto *screen = QGuiApplication::screenAt(caret.center());
    if (!screen)
        screen = QGuiApplication::primaryScreen();
    if (!screen)
        return false;
    const auto available = screen->availableGeometry().adjusted(8, 8, -8, -8);
    const int below = qMax(0, available.bottom() - caret.bottom() - gap);
    const int above = qMax(0, caret.top() - gap - available.top());
    const bool down = below >= hint->height() || below >= above;
    const int room = down ? below : above;
    if (room < 28) {
        hint->hide();
        return false;
    }
    hint->resize(qMin(hint->width(), available.width()), qMin(hint->height(), room));
    const int x = qBound(available.left(), caret.left(), qMax(available.left(), available.right() - hint->width() + 1));
    const int y = down ? caret.bottom() + gap + 1 : caret.top() - gap - hint->height();
    hint->move(x, y);
    return true;
}
class DiagnosticCard final : public PopupSurface {
    QLabel *title_, *body_, *footer_;
    QWidget *fixBar_ = nullptr;
    QHBoxLayout *fixLayout_ = nullptr;
    QTimer expiry_;
    QString fullMessage_;
    QString appliedThemeSig_;
    QString appliedTitleColor_;

public:
    explicit DiagnosticCard(QWidget *owner) : PopupSurface(owner, Qt::Tool | Qt::WindowDoesNotAcceptFocus) {
        setObjectName("sqlDiagnosticCard");
        setFocusPolicy(Qt::NoFocus);
        setAttribute(Qt::WA_ShowWithoutActivating);
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(15, 12, 15, 11);
        layout->setSpacing(7);
        title_ = new QLabel(this);
        title_->setObjectName("diagnosticCardTitle");
        body_ = new QLabel(this);
        body_->setObjectName("diagnosticCardBody");
        body_->setWordWrap(true);
        footer_ = new QLabel(this);
        footer_->setObjectName("diagnosticCardFooter");
        footer_->setWordWrap(true);
        for (auto *label : {title_, body_, footer_}) {
            label->setTextFormat(Qt::PlainText);
            layout->addWidget(label);
        }
        body_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        fixBar_ = new QWidget(this);
        fixBar_->setObjectName("diagnosticQuickFixBar");
        fixLayout_ = new QHBoxLayout(fixBar_);
        fixLayout_->setContentsMargins(0, 0, 0, 0);
        fixLayout_->setSpacing(6);
        fixBar_->hide();
        layout->addWidget(fixBar_);
        auto *copy = new QPushButton("复制详情", this);
        copy->setObjectName("copySqlDiagnostic");
        copy->setFocusPolicy(Qt::NoFocus);
        layout->addWidget(copy, 0, Qt::AlignRight);
        connect(copy, &QPushButton::clicked, this, [this] { QApplication::clipboard()->setText(fullMessage_); });
        applyCardTheme();
        expiry_.setSingleShot(true);
        connect(&expiry_, &QTimer::timeout, this, &QWidget::hide);
    }
    void applyCardTheme() {
        const auto &c = activeThemeSpec().colors;
        const QString sig = c.textPrimary + QLatin1Char('|') + c.textMuted;
        if (appliedThemeSig_ == sig)
            return;
        appliedThemeSig_ = sig;
        setStyleSheet(QStringLiteral(
                          "QLabel{background:transparent;border:0;color:%1;font-size:12px;}"
                          "QLabel#diagnosticCardTitle{font-size:13px;font-weight:600;}"
                          "QLabel#diagnosticCardFooter{color:%2;font-size:11px;}")
                          .arg(c.textPrimary, c.textMuted));
    }
    void present(const QString &title, const QString &body, const QString &footer, bool error, const QRect &caret,
                 const QVector<QPair<QString, std::function<void()>>> &fixes = {}) {
        applyCardTheme();
        const auto &c = activeThemeSpec().colors;
        const QString titleColor = error ? c.danger : c.warning;
        title_->setText((error ? QString::fromUtf8("●  ") : QString::fromUtf8("ℹ  ")) + title);
        if (appliedTitleColor_ != titleColor) {
            appliedTitleColor_ = titleColor;
            title_->setStyleSheet(QStringLiteral("color:%1").arg(titleColor));
        }
        fullMessage_ = body.left(32768);
        body_->setText(body.size() <= 1600 ? body : body.left(1600) + "…");
        footer_->setText(footer);
        if (fixBar_ && fixLayout_) {
            while (QLayoutItem *item = fixLayout_->takeAt(0)) {
                if (QWidget *w = item->widget()) w->deleteLater();
                delete item;
            }
            const int maxFixes = qMin(fixes.size(), 3);
            for (int i = 0; i < maxFixes; ++i) {
                auto *btn = new QPushButton(fixes.at(i).first, fixBar_);
                btn->setFocusPolicy(Qt::NoFocus);
                btn->setProperty("i18nSkip", true);
                const auto cb = fixes.at(i).second;
                connect(btn, &QPushButton::clicked, this, [this, cb] {
                    hide();
                    if (cb) cb();
                });
                fixLayout_->addWidget(btn);
            }
            fixLayout_->addStretch(1);
            fixBar_->setVisible(maxFixes > 0);
        }
        auto *screen = QGuiApplication::screenAt(caret.center());
        const int width = qMax(160, qMin(440, screen ? screen->availableGeometry().width() - 32 : 440));
        setFixedWidth(width);
        adjustSize();
        if (placeEditorHint(this, caret, 10)) {
            show();
            expiry_.start(12000);
        }
    }
    void leaveEditor() {
        if (isVisible() && !underMouse())
            expiry_.start(450);
    }

protected:
    bool event(QEvent *event) override {
        if (event->type() == QEvent::Enter)
            expiry_.stop();
        if (event->type() == QEvent::Leave)
            expiry_.start(450);
        return QFrame::event(event);
    }
};
inline QIcon databaseIcon(quesail::DatabaseKind kind) {
    using K = quesail::DatabaseKind;
    if (kind == K::Ssh)
        return quickActionIcon(QuickActionIcon::Terminal);
    auto artwork = quesail::databaseKindKey(kind);
    switch (kind) {
    case K::CustomJdbc:
        artwork = "jdbcx";
        break;
    case K::CustomMySql:
        artwork = "mysql";
        break;
    case K::IvorySql:
    case K::CustomPostgres:
        artwork = "postgres";
        break;
    case K::Doltgres:
        artwork = "dolt";
        break;
    case K::PolarDbX:
    case K::PolarDbXStandard:
        artwork = "polardb";
        break;
    case K::HsqlDb:
    case K::Derby:
        artwork = "jdbcx";
        break;
    case K::H2Legacy:
        artwork = "h2";
        break;
    case K::DatabricksSql:
        artwork = "databricks";
        break;
    case K::SapHana:
        artwork = "saphana";
        break;
    case K::Kylin:
        artwork = "apache-kylin";
        break;
    case K::GBase8a:
    case K::GBase8s:
    case K::GBase8c:
        artwork = "gbase";
        break;
    case K::XuguDb:
        artwork = "xugu";
        break;
    case K::Inceptor:
        artwork = "transwarp-inceptor";
        break;
    case K::ArgoDb:
        artwork = "hive";
        break;
    case K::InfluxDb3:
        artwork = "influxdb";
        break;
    case K::Cache:
        artwork = "iris";
        break;
    case K::SparkSql:
        artwork = "spark-logo";
        break;
    case K::Ignite2:
    case K::Ignite3:
        artwork = "apache-ignite";
        break;
    case K::NebulaGraph:
        artwork = "nebula";
        break;
    case K::SpannerPostgres:
        artwork = "spanner";
        break;
    case K::PrestoSql:
        artwork = "presto";
        break;
    case K::EtcdV2:
        artwork = "etcd";
        break;
    case K::PolarDbMySql:
    case K::PolarDbPostgres:
        artwork = "polardb";
        break;
    case K::OceanBaseOracle:
        artwork = "oceanbase";
        break;
    case K::Dameng:
        artwork = "dm";
        break;
    default:
        break;
    }
    const auto resource = ":/database-icons/" + artwork + ".png";
    if (QFile::exists(resource))
        return QIcon(resource);

    QColor color;
    QString label;
    switch (kind) {
    case K::MySQL:
        color = QColor("#388db3");
        label = "M";
        break;
    case K::MariaDB:
        color = QColor("#86634b");
        label = "m";
        break;
    case K::PostgreSQL:
        color = QColor("#426c97");
        label = "P";
        break;
    case K::Oracle:
        color = QColor("#cf5553");
        label = "O";
        break;
    case K::SQLServer:
        color = QColor("#9c5b63");
        label = "T";
        break;
    case K::SQLite:
        color = QColor("#459bb9");
        label = "S";
        break;
    case K::Dameng:
        color = QColor("#287e81");
        label = "DM";
        break;
    case K::TiDB:
        color = QColor("#986346");
        label = "Ti";
        break;
    case K::OceanBaseOracle:
    case K::OceanBase:
        color = QColor("#7469ad");
        label = "B";
        break;
    case K::AliyunOss:
        color = QColor("#e67e22");
        label = "OSS";
        break;
    case K::TencentCos:
        color = QColor("#1f80d8");
        label = "COS";
        break;
    case K::AmazonS3:
        color = QColor("#c86428");
        label = "S3";
        break;
    case K::QiniuKodo:
        color = QColor("#0096c7");
        label = "QN";
        break;
    case K::Telnet:
        color = QColor("#5d7085");
        label = "TEL";
        break;
    case K::SerialPort:
        color = QColor("#3c8d7a");
        label = "COM";
        break;
    case K::TcpSocket:
        color = QColor("#5468b5");
        label = "TCP";
        break;
    case K::Kubernetes:
        color = QColor("#326ce5");
        label = "K8s";
        break;
    case K::Ldap:
        color = QColor("#7a59a8");
        label = "DIR";
        break;
    default:
        color = QColor("#748491");
        label = "?";
        break;
    }
    QPixmap pixmap(64, 64);
    pixmap.fill(Qt::transparent);
    QPainter p(&pixmap);
    p.setRenderHint(QPainter::Antialiasing);
    p.scale(2, 2);
    p.setPen(QPen(color.darker(120), 1));
    p.setBrush(color.lighter(155));
    p.drawRect(QRectF(5, 8, 22, 17));
    p.drawEllipse(QRectF(5, 20, 22, 9));
    p.setBrush(color);
    p.drawEllipse(QRectF(5, 4, 22, 10));
    p.setPen(color.darker(170));
    p.setFont(QFont("Arial", 11, QFont::Bold));
    p.drawText(QRectF(5, 11, 22, 17), Qt::AlignCenter, label);
    return QIcon(pixmap);
}

// Connection pickers retain the native combo box icon slot and menu layout.
inline QIcon connectionListIcon(quesail::DatabaseKind kind) {
    static QHash<int, QIcon> icons;
    const auto key = static_cast<int>(kind);
    const auto existing = icons.constFind(key);
    if (existing != icons.cend())
        return existing.value();
    const auto artwork = databaseIcon(kind).pixmap(128, 128);
    const int margin = qMin(artwork.width(), artwork.height()) / 16;
    const QIcon icon(artwork.copy(artwork.rect().adjusted(margin, margin, -margin, -margin)));
    icons.insert(key, icon);
    return icon;
}

class EnlargedItemIconDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        QStyleOptionViewItem item(option);
        initStyleOption(&item, index);
        const auto *style = item.widget ? item.widget->style() : QApplication::style();
        const auto decoration = style->subElementRect(QStyle::SE_ItemViewItemDecoration, &item, item.widget);
        if (item.icon.isNull() || decoration.isEmpty()) {
            paintItemContents(painter, *style, item, index);
            return;
        }
        const auto text = style->subElementRect(QStyle::SE_ItemViewItemText, &item, item.widget);
        const auto artwork = artworkForPainting(item, index);
        static const QIcon emptyIcon = [] {
            QPixmap pixmap(64, 64);
            pixmap.fill(Qt::transparent);
            return QIcon(pixmap);
        }();
        item.icon = emptyIcon;
        paintItemContents(painter, *style, item, index);

        auto clip = item.rect;
        if (!item.text.isEmpty() && !text.isEmpty()) {
            if (decoration.right() < text.left())
                clip.setRight(text.left() - 1);
            else if (decoration.left() > text.right())
                clip.setLeft(text.right() + 1);
        }
        const auto mode = !(item.state & QStyle::State_Enabled)   ? QIcon::Disabled
                          : (item.state & QStyle::State_Selected) ? QIcon::Selected
                                                                  : QIcon::Normal;
        const auto state = item.state & QStyle::State_Open ? QIcon::On : QIcon::Off;
        painter->save();
        painter->setClipRect(clip, Qt::IntersectClip);
        artwork.paint(painter, artworkRect(decoration), Qt::AlignCenter, mode, state);
        painter->restore();
    }

protected:
    virtual void paintItemContents(QPainter *painter, const QStyle &style, const QStyleOptionViewItem &option,
                                   const QModelIndex &) const {
        style.drawControl(QStyle::CE_ItemViewItem, &option, painter, option.widget);
    }

    virtual QRect artworkRect(const QRect &decoration) const { return decoration.adjusted(-2, -2, 2, 2); }

    virtual QIcon artworkForPainting(const QStyleOptionViewItem &item, const QModelIndex &) const { return item.icon; }
};

inline QIcon decorateIconWithHealthBadge(const QIcon &baseIcon,
                                         quesail::CatalogObjectHealth health,
                                         const quesail::ThemeSpec &themeSpec) {
    if (baseIcon.isNull() || health == quesail::CatalogObjectHealth::Normal)
        return baseIcon;
    constexpr int kLogical = 32;
    constexpr qreal kDpr = 2.0;
    QPixmap canvas(int(kLogical * kDpr), int(kLogical * kDpr));
    canvas.setDevicePixelRatio(kDpr);
    canvas.fill(Qt::transparent);

    QPainter painter(&canvas);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    baseIcon.paint(&painter, QRect(0, 0, kLogical, kLogical), Qt::AlignCenter, QIcon::Normal, QIcon::Off);

    const QColor badgeFill = health == quesail::CatalogObjectHealth::Invalid
        ? QColor(themeSpec.colors.danger)
        : QColor(themeSpec.colors.warning);
    const QColor haloColor(themeSpec.colors.bgSurface);
    const QColor optLight(themeSpec.colors.menuPopupSelectedFg);
    const QColor optDark(themeSpec.colors.textPrimary);
    const QColor glyphColor =
        quesail::computeWcagContrastRatio(optLight, badgeFill) >=
                quesail::computeWcagContrastRatio(optDark, badgeFill)
            ? optLight
            : optDark;

    const QPointF center(22.5, 22.5);
    constexpr qreal radius = 8.4;
    painter.setPen(QPen(haloColor, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(badgeFill);
    painter.drawEllipse(center, radius, radius);

    painter.setPen(QPen(glyphColor, 2.6, Qt::SolidLine, Qt::RoundCap));
    painter.drawLine(QPointF(center.x(), center.y() - 4.7), QPointF(center.x(), center.y() + 0.9));
    painter.setPen(Qt::NoPen);
    painter.setBrush(glyphColor);
    painter.drawEllipse(QPointF(center.x(), center.y() + 4.0), 1.55, 1.55);
    return QIcon(canvas);
}
void syncNativeWindowTitleBar(QWidget *window, const quesail::ThemeSpec &spec);
void syncNativeAppAppearance(const quesail::ThemeSpec &spec);
QStringList registerBundledAndCustomUiFonts(const QString &dataDirectory = {});
QStringList bundledUiFontFamilies();
QString importCustomUiFontFile(const QString &sourcePath, const QString &dataDirectory, QString *error = nullptr);
QString currentUiFontFamily();
int currentUiFontSizePx();
void setActiveUiFont(const QString &family, int sizePx);
QString resolvedUiFontFamilyCss(const QString &preferredFamily);
#ifdef Q_OS_MACOS
void syncMacWindowTitleBar(QWidget *window, const quesail::ThemeSpec &spec);
void syncMacAppAppearance(const quesail::ThemeSpec &spec);
void syncNativeMouseButtons(QWidget *anchor = nullptr, bool flushEvents = true);
void installNativeMouseSyncFilter(QCoreApplication *app);
void injectNativeRightMouseDownForTest(QWidget *target, const QPoint &localPos);
#endif
inline QIcon objectIcon(const QString &kind, bool expandable = false) {
    using Icon = QuickActionIcon;
    static const QHash<QString, Icon> glyphs{{"connection", Icon::Plug},
                                             {"database", Icon::Database},
                                             {"schema", Icon::Folder},
                                             {"table", Icon::Tables},
                                             {"tables", Icon::Tables},
                                             {"newTable", Icon::NewTable},
                                             {"alterTable", Icon::EditTable},
                                             {"view", Icon::Views},
                                             {"views", Icon::Views},
                                             {"materializedView", Icon::Views},
                                             {"materializedViews", Icon::Views},
                                             {"function", Icon::Functions},
                                             {"functions", Icon::Functions},
                                             {"procedure", Icon::Procedures},
                                             {"procedures", Icon::Procedures},
                                             {"query", Icon::Query},
                                             {"refresh", Icon::Refresh},
                                             {"column", Icon::Columns},
                                             {"index", Icon::Key},
                                             {"indexes", Icon::Key},
                                             {"primaryKey", Icon::Key},
                                             {"uniqueKey", Icon::Key},
                                             {"redisKey", Icon::Key},
                                             {"redisKeys", Icon::Key},
                                             {"keys", Icon::Key},
                                             {"foreignKey", Icon::Link},
                                             {"foreignKeys", Icon::Link},
                                             {"check", Icon::Check},
                                             {"checks", Icon::Check},
                                             {"trigger", Icon::Triggers},
                                             {"triggers", Icon::Triggers},
                                             {"columns", Icon::Columns},
                                             {"parameter", Icon::Settings},
                                             {"parameters", Icon::Settings},
                                             {"package", Icon::Functions},
                                             {"packages", Icon::Functions},
                                             {"packageSpec", Icon::Functions},
                                             {"packageBody", Icon::Procedures},
                                             {"sequence", Icon::Sequence},
                                             {"sequences", Icon::Sequence},
                                             {"querySnippets", Icon::Query},
                                             {"querySnippet", Icon::Document},
                                             {"snippetGroup", Icon::Folder},
                                             {"tableGroup", Icon::Folder},
                                             {"users", Icon::Users},
                                             {"events", Icon::Events},
                                             {"event", Icon::Events},
                                             {"mongoCollection", Icon::Tables},
                                             {"mongoCollections", Icon::Tables},
                                             {"searchIndexes", Icon::Tables},
                                             {"searchIndex", Icon::Tables},
                                             {"searchAliases", Icon::Link},
                                             {"searchAlias", Icon::Link},
                                             {"searchTemplates", Icon::Document},
                                             {"searchTemplate", Icon::Document},
                                             {"constraints", Icon::Check},
                                             {"vectorDatabase", Icon::Database},
                                             {"vectorCollection", Icon::Tables},
                                             {"vectorField", Icon::Columns},
                                             {"vectorIndex", Icon::Key},
                                             {"vectorPartition", Icon::Folder},
                                             {"vectorAlias", Icon::Link},
                                             {"vectorTenant", Icon::Users},
                                             {"vectorPropertyIndex", Icon::Key},
                                             {"hivePartition", Icon::Tables},
                                             {"hivePartitions", Icon::Tables},
                                             {"tdChildren", Icon::Tables},
                                             {"tdStables", Icon::Tables},
                                             {"iotdbDevice", Icon::Network},
                                             {"iotdbDevices", Icon::Network},
                                             {"iotdbMeasurements", Icon::Bi},
                                             {"neoLabel", Icon::Network},
                                             {"neoLabels", Icon::Network},
                                             {"neoType", Icon::Link},
                                             {"neoTypes", Icon::Link},
                                             {"nebulaSpace", Icon::Network},
                                             {"nebulaTag", Icon::Network},
                                             {"nebulaTags", Icon::Network},
                                             {"nebulaEdge", Icon::Link},
                                             {"nebulaEdges", Icon::Link},
                                             {"etcdDirectory", Icon::Folder},
                                             {"etcdKey", Icon::Key},
                                             {"etcdKeys", Icon::Key},
                                             {"consulKeys", Icon::Key},
                                             {"consulKey", Icon::Key},
                                             {"consulPrefix", Icon::Folder},
                                             {"nacosNamespaces", Icon::Folder},
                                             {"nacosNamespace", Icon::Folder},
                                             {"nacosConfig", Icon::Document},
                                             {"consulAcl", Icon::Protection},
                                             {"consulToken", Icon::Key},
                                             {"consulTokens", Icon::Key},
                                             {"consulRole", Icon::Users},
                                             {"consulRoles", Icon::Users},
                                             {"consulPolicy", Icon::Document},
                                             {"consulPolicies", Icon::Document},
                                             {"etcdStatus", Icon::Bi},
                                             {"zooNode", Icon::Network},
                                             {"zooStatus", Icon::Bi},
                                             {"nativeWireInfo", Icon::Plug},
                                             {"httpServiceInfo", Icon::Info},
                                             {"kafkaBrokers", Icon::Network},
                                             {"kafkaGroup", Icon::Users},
                                             {"kafkaGroups", Icon::Users},
                                             {"kafkaPartition", Icon::Tables},
                                             {"kafkaTopic", Icon::Message},
                                             {"kafkaTopics", Icon::Message},
                                             {"pulsarTenants", Icon::Users},
                                             {"pulsarTenant", Icon::Users},
                                             {"pulsarNamespace", Icon::Folder},
                                             {"pulsarTopic", Icon::Message},
                                             {"pulsarTopics", Icon::Message},
                                             {"pulsarPartitions", Icon::Tables},
                                             {"pulsarPartition", Icon::Tables},
                                             {"pulsarSubscriptions", Icon::Users},
                                             {"pulsarSubscription", Icon::Users},
                                             {"rocketQueue", Icon::Message},
                                             {"rabbitConsumers", Icon::Users},
                                             {"rocketBrokers", Icon::Network},
                                             {"rocketGroup", Icon::Users},
                                             {"rocketGroups", Icon::Users},
                                             {"rocketTopic", Icon::Message},
                                             {"rocketTopics", Icon::Message},
                                             {"rocketQueues", Icon::Sequence},
                                             {"rocketOffsets", Icon::Sequence},
                                             {"salesforceObjects", Icon::Tables},
                                             {"salesforceObject", Icon::Tables},
                                             {"salesforceField", Icon::Columns},
                                             {"mqttTopics", Icon::Message},
                                             {"mqttTopic", Icon::Message},
                                             {"pubSubTopic", Icon::Message},
                                             {"pubSubSubscription", Icon::Message},
                                             {"serviceBusQueue", Icon::Message},
                                             {"sqsQueue", Icon::Message},
                                             {"artemisQueue", Icon::Message},
                                             {"artemisAddress", Icon::Message},
                                             {"natsInfo", Icon::Info},
                                             {"natsStream", Icon::Message},
                                             {"natsConsumer", Icon::Message},
                                             {"rabbitQueue", Icon::Message},
                                             {"rabbitQueues", Icon::Message},
                                             {"rabbitBindings", Icon::Link},
                                             {"rabbitExchange", Icon::Compare},
                                             {"rabbitExchanges", Icon::Compare},
                                             {"rabbitOverview", Icon::Bi},
                                             {"rabbitVhost", Icon::Network},
                                             {"rabbitVhosts", Icon::Network},
                                             {"ssh_terminal", Icon::Terminal},
                                             {"ssh_sftp", Icon::Folder},
                                             {"ssh_forwards", Icon::Network},
                                             {"ssh_processes", Icon::Bi},
                                             {"ssh_monitor", Icon::Bi},
                                             {"ssh_systemd", Icon::Settings},
                                             {"ssh_nginx", Icon::Document},
                                             {"ssh_docker", Icon::Tables},
                                             {"ssh_frp", Icon::Link},
                                             {"ssh_dns", Icon::Network},
                                             {"ssh_firewall", Icon::Protection},
                                             {"ssh_python", Icon::Functions},
                                             {"ssh_updates", Icon::Refresh},
                                             {"ssh_file_search", Icon::Search},
                                             {"storage_bucket", Icon::Folder},
                                             {"k8s_namespace", Icon::Folder},
                                             {"k8s_resource_kind", Icon::Tables},
                                             {"ldap_entry", Icon::Users}};
    const auto glyph = glyphs.constFind(kind);
    return quickActionIcon(glyph != glyphs.cend() ? *glyph : expandable ? Icon::Folder : Icon::Document, false);
}
inline void setActionIcon(QAction *action, QuickActionIcon icon) {
    action->setIcon(quickActionIcon(icon, false));
    action->setIconVisibleInMenu(true);
}
template <class... Args> QAction *addIconAction(QMenu &menu, QuickActionIcon icon, Args &&...args) {
    auto *action = menu.addAction(std::forward<Args>(args)...);
    if (!action->text().isEmpty()) {
        action->setProperty("i18nKey", action->text());
        action->setText(quesail::trText(action->text()));
    }
    setActionIcon(action, icon);
    return action;
}
inline QMenu *addIconMenu(QMenu &menu, QuickActionIcon icon, const QString &title) {
    auto *submenu = menu.addMenu(quesail::trText(title));
    submenu->menuAction()->setProperty("i18nKey", title);
    setActionIcon(submenu->menuAction(), icon);
    return submenu;
}
inline QString translateErrorText(const QString &text) {
    if (text.isEmpty())
        return text;
    const QString direct = quesail::trText(text);
    if (direct != text)
        return direct;
    const auto translateLine = [](const QString &line) -> QString {
        if (line.isEmpty())
            return line;
        const QString translated = quesail::trText(line);
        if (translated != line)
            return translated;
        // Pack keys for appended status lines (e.g. "\n本次修改已回滚。") start with a leading newline.
        const QString prefixedKey = QLatin1Char('\n') + line;
        const QString prefixed = quesail::trText(prefixedKey);
        if (prefixed != prefixedKey)
            return prefixed.startsWith(QLatin1Char('\n')) ? prefixed.mid(1) : prefixed;
        return line;
    };
    if (!text.contains(QLatin1Char('\n')))
        return translateLine(text);
    QStringList lines = text.split(QLatin1Char('\n'));
    for (QString &line : lines)
        line = translateLine(line);
    return lines.join(QLatin1Char('\n'));
}
inline void setTextMenuIcons(QMenu &menu) {
    using Icon = QuickActionIcon;
    struct StandardTextAction {
        Icon icon;
        const char *i18nKey;
    };
    static const QHash<QString, StandardTextAction> actions{
        {"edit-undo", {Icon::Undo, "撤销"}},
        {"edit-redo", {Icon::Redo, "重做"}},
        {"edit-cut", {Icon::Cut, "剪切"}},
        {"edit-copy", {Icon::Copy, "复制"}},
        {"edit-paste", {Icon::Paste, "粘贴"}},
        {"edit-delete", {Icon::Remove, "删除"}},
        {"select-all", {Icon::SelectAll, "全选"}},
        {"edit-select-all", {Icon::SelectAll, "全选"}},
    };
    for (auto *action : menu.actions()) {
        const auto it = actions.constFind(action->objectName());
        if (it == actions.cend())
            continue;
        setActionIcon(action, it->icon);
        const QString key = QString::fromUtf8(it->i18nKey);
        const QString existingText = action->text();
        const int tabPos = existingText.indexOf(QLatin1Char('\t'));
        const QString shortcutSuffix = tabPos >= 0 ? existingText.mid(tabPos) : QString{};
        action->setProperty("i18nKey", key);
        action->setText(quesail::trText(key) + shortcutSuffix);
    }
}
inline void setButtonIcon(QToolButton *button, QuickActionIcon icon, const QColor &foreground = {}) {
    button->setIcon(quickActionIcon(icon, false, foreground));
    button->setIconSize(QSize(15, 15));
    // Qt 会在带文字按钮的 sizeHint 里给文字加两个空格的宽度。
    // 图标和文字从起始边绘制时，这段留白落在文字末端，从左到右排列时在右侧。
    button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
}
class Button : public QToolButton {
public:
    Button(const QString &text, const QString &name = {}, QWidget *parent = nullptr) : QToolButton(parent) {
        setText(text);
        setObjectName(name);
        setCursor(Qt::PointingHandCursor);
        setToolButtonStyle(Qt::ToolButtonTextOnly);
    }
    Button(const QString &text, const QString &name, QuickActionIcon icon, QWidget *parent = nullptr)
        : Button(text, name, parent) {
        setButtonIcon(this, icon);
    }

    QSize sizeHint() const override {
        auto hint = QToolButton::sizeHint();
        QStyleOptionToolButton option;
        initStyleOption(&option);
        const auto reserved =
            QStyleOptionToolButton::HasMenu | QStyleOptionToolButton::MenuButtonPopup | QStyleOptionToolButton::Arrow;
        if (option.toolButtonStyle == Qt::ToolButtonTextBesideIcon && !option.icon.isNull() && !option.text.isEmpty() &&
            !(option.features & reserved)) {
            // 扣除 Qt 在文字末端多计的两个空格，保留样式表定义的内边距和最小宽度。
            const int extra = 2 * option.fontMetrics.horizontalAdvance(QLatin1Char(' '));
            hint.setWidth(qMax(minimumWidth(), hint.width() - extra));
        }
        return hint;
    }
};
class ToolbarMenu final : public QMenu {
public:
    explicit ToolbarMenu(QToolButton *anchor, Qt::AlignmentFlag alignment)
        : QMenu(anchor), anchor_(anchor), alignment_(alignment) {
        setObjectName("toolbarPopup");
        setMinimumWidth(160);
        setSeparatorsCollapsible(true);
        preparePopupWindow(*this);
    }

    void setVisible(bool visible) override {
        if (visible) {
            ensurePolished();
            const QRect rect = targetGeometry();
            if (rect.isValid())
                setGeometry(rect);
        }
        QMenu::setVisible(visible);
        if (visible) {
            const QRect rect = targetGeometry();
            if (rect.isValid()) {
                if (geometry() != rect)
                    setGeometry(rect);
            } else {
                const QSize target = sizeHint();
                if (target.isValid() && size() != target)
                    resize(target);
            }
        }
    }

protected:
    void paintEvent(QPaintEvent *event) override {
        paintPopupSurface(*this, activeThemeSpec().colors.menuPopupBg);
        QMenu::paintEvent(event);
    }

private:
    QRect targetGeometry() const {
        const QSize target = sizeHint();
        if (!target.isValid() || !anchor_ || !anchor_->isVisible())
            return {};
        const auto anchor = QRect(anchor_->mapToGlobal(QPoint{}), anchor_->size());
        const auto *display = QGuiApplication::screenAt(anchor.center());
        if (!display)
            display = anchor_->screen();
        if (!display)
            return QRect(pos(), target);
        const auto screen = display->availableGeometry().adjusted(4, 4, -4, -4);
        constexpr int gap = 4;
        const int left = alignment_ == Qt::AlignRight ? anchor.right() + 1 - target.width() : anchor.left();
        const int below = anchor.bottom() + 1 + gap;
        const int above = anchor.top() - target.height() - gap;
        const int top = below + target.height() > screen.bottom() + 1 && above >= screen.top() ? above : below;
        return QRect(
            qBound(screen.left(), left, qMax(screen.left(), screen.right() + 1 - target.width())),
            qBound(screen.top(), top, qMax(screen.top(), screen.bottom() + 1 - target.height())),
            target.width(), target.height());
    }

    QToolButton *anchor_;
    Qt::AlignmentFlag alignment_;
};
inline QMenu *attachToolbarMenu(QToolButton *button, Qt::AlignmentFlag alignment = Qt::AlignLeft) {
    button->setProperty("toolbarMenu", true);
    auto *menu = new ToolbarMenu(button, alignment);
    button->setMenu(menu);
    button->setPopupMode(QToolButton::InstantPopup);
    return menu;
}
inline void compactToolbarRow(QHBoxLayout *row, int top = 2, int bottom = 2, int sides = 4) {
    // 整行内容距离工具栏四周的外边距，顺序为左、上、右、下。
    row->setContentsMargins(sides, top, sides, bottom);
    // 相邻控件边框之间的间隙。按钮本身的内边距由 applyTheme 中的 padding 控制。
    row->setSpacing(1);
    if (auto *toolbar = row->parentWidget()) {
        toolbar->setProperty("compactToolbar", true);
        toolbar->setSizePolicy(toolbar->sizePolicy().horizontalPolicy(), QSizePolicy::Fixed);
    }
}
// Compact command row with reachable overflow actions at narrow window sizes.
class OverflowStrip : public QWidget {
    QHBoxLayout *row_;
    Button *more_;
    QMenu *menu_;
    QList<QToolButton *> buttons_;
    QWidget *status_ = nullptr;
    bool pending_ = false;
    void schedule() {
        if (pending_)
            return;
        pending_ = true;
        QTimer::singleShot(0, this, [this] {
            pending_ = false;
            fit();
        });
    }
    void fit() {
        if (buttons_.isEmpty() || !isVisible())
            return;
        const auto margins = row_->contentsMargins();
        const int gap = row_->spacing();
        const int available = width() - margins.left() - margins.right() + gap;
        int fixedNeeded = 0;
        for (int i = 0; i < row_->count(); ++i) {
            auto *widget = row_->itemAt(i)->widget();
            if (widget && widget != more_ && widget != status_ && !widget->isHidden() &&
                !buttons_.contains(qobject_cast<QToolButton *>(widget)))
                fixedNeeded += qMax(widget->sizeHint().width(), widget->minimumWidth()) + gap;
        }
        QList<QToolButton *> eligible;
        int buttonsNeeded = 0;
        for (auto *button : buttons_) {
            if (button->property("overflowExcluded").toBool()) {
                button->hide();
                continue;
            }
            eligible.append(button);
            buttonsNeeded += button->sizeHint().width() + gap;
        }
        const int minStatusReserve = status_ ? qMin(180, status_->sizeHint().width()) + gap : 0;
        int needed = fixedNeeded + buttonsNeeded + minStatusReserve;
        int visible = eligible.size();
        if (visible && needed > available) {
            needed += more_->sizeHint().width() + gap;
            while (visible && needed > available)
                needed -= eligible[--visible]->sizeHint().width() + gap;
        }
        for (int i = 0; i < eligible.size(); ++i)
            eligible[i]->setVisible(i < visible);
        if (status_) {
            const int usedWithoutStatus = needed - minStatusReserve;
            const int leftover = available - usedWithoutStatus - gap;
            status_->setVisible(leftover >= 120);
            if (leftover >= 120) {
                const int statusCap = qMin(460, leftover);
                status_->setMaximumWidth(statusCap);
                if (auto *lbl = qobject_cast<QLabel *>(status_)) {
                    const QString full = lbl->property("_fullStatusText").toString();
                    if (!full.isEmpty())
                        lbl->setText(lbl->fontMetrics().elidedText(full, Qt::ElideRight, statusCap));
                }
            }
        }
        more_->setVisible(visible < eligible.size());
    }

protected:
    void showEvent(QShowEvent *e) override {
        QWidget::showEvent(e);
        schedule();
    }
    void resizeEvent(QResizeEvent *e) override {
        QWidget::resizeEvent(e);
        schedule();
    }
    bool event(QEvent *e) override {
        if (e->type() == QEvent::LayoutRequest)
            schedule();
        return QWidget::event(e);
    }

public:
    explicit OverflowStrip(QWidget *parent = nullptr) : QWidget(parent) {
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        row_ = new QHBoxLayout(this);
        row_->setSizeConstraint(QLayout::SetNoConstraint);
        compactToolbarRow(row_);
        more_ = new Button("更多", "queryToolbarMore", this);
        menu_ = attachToolbarMenu(more_, Qt::AlignRight);
        more_->hide();
        connect(menu_, &QMenu::aboutToShow, this, [this] {
            menu_->clear();
            for (auto *button : buttons_)
                if (button->isHidden() && !button->property("overflowExcluded").toBool()) {
                    auto *action = button->menu() ? menu_->addMenu(button->menu()) : menu_->addAction(quesail::trText(button->text()));
                    action->setText(quesail::trText(button->text()));
                    action->setIcon(button->icon());
                    action->setIconVisibleInMenu(true);
                    action->setEnabled(button->isEnabled());
                    action->setToolTip(quesail::trText(button->toolTip()));
                    if (!button->menu()) {
                        action->setCheckable(button->isCheckable());
                        action->setChecked(button->isChecked());
                        if (button->isChecked())
                            setActionIcon(action, QuickActionIcon::Check);
                        QPointer<QToolButton> target(button);
                        connect(action, &QAction::triggered, this, [target] {
                            if (target)
                                target->click();
                        });
                    }
                }
        });
    }
    QHBoxLayout *row() const { return row_; }
    void complete(QList<QToolButton *> buttons, QWidget *status = nullptr) {
        buttons_ = std::move(buttons);
        status_ = status;
        if (status_)
            status_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        row_->addWidget(more_);
        schedule();
    }
    QSize minimumSizeHint() const override { return {100, QWidget::minimumSizeHint().height()}; }
};
class CategoryList : public QListWidget {
public:
    explicit CategoryList(QWidget *parent = nullptr) : QListWidget(parent) {
        setSelectionMode(QAbstractItemView::SingleSelection);
        setUniformItemSizes(true);
        setProperty("categoryList", true);
    }
};
class TextInput : public QLineEdit {
public:
    using QLineEdit::QLineEdit;
};
class MultiLineInput : public QPlainTextEdit {
public:
    explicit MultiLineInput(QWidget *parent = nullptr) : QPlainTextEdit(parent) {
        setProperty("multiLineInput", true);
    }
};
enum class ThemeMode { Light, Dark };

inline QString currentThemeId() { return quesail::currentThemeId(); }
inline void setCurrentThemeId(const QString &id) { quesail::setCurrentThemeId(id); }
inline quesail::ThemeSpec activeThemeSpec() { return quesail::activeThemeSpec(); }

inline ThemeMode currentThemeMode() {
    return quesail::activeThemeSpec().isDark ? ThemeMode::Dark : ThemeMode::Light;
}

inline void setCurrentThemeMode(ThemeMode mode) {
    quesail::setCurrentThemeId(mode == ThemeMode::Dark ? QStringLiteral("dark")
                                                       : QStringLiteral("light"));
}

inline bool detectSystemDarkTheme() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    if (const auto *hints = QGuiApplication::styleHints()) {
        const auto scheme = hints->colorScheme();
        if (scheme == Qt::ColorScheme::Dark)
            return true;
        if (scheme == Qt::ColorScheme::Light)
            return false;
    }
#endif
    if (qApp)
        return qApp->palette().color(QPalette::Window).lightness() < 128;
    return false;
}

inline QString resolveThemeId(const QString &setting,
                              std::optional<bool> osDarkOverride = std::nullopt) {
    const QString lower = setting.trimmed().toLower();
    if (lower == QLatin1String("system") || lower == QLatin1String("auto")) {
        const bool isDark = osDarkOverride.has_value() ? *osDarkOverride : detectSystemDarkTheme();
        return quesail::resolveThemeId(lower, isDark);
    }
    return quesail::resolveThemeId(lower, false);
}

inline ThemeMode resolveThemeMode(const QString &setting,
                                  std::optional<bool> osDarkOverride = std::nullopt) {
    const QString resolvedId = resolveThemeId(setting, osDarkOverride);
    return quesail::themeSpecById(resolvedId).isDark ? ThemeMode::Dark : ThemeMode::Light;
}

inline void drawChevron(QPainter &painter, const QRect &bounds, const QColor &color, Qt::ArrowType arrow,
                        qreal maxHalfMajor = 3.5, qreal maxHalfMinor = 1.8) {
    if (!bounds.isValid() || bounds.width() < 4 || bounds.height() < 4)
        return;
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(color, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    const QRectF r(bounds);
    const QPointF c = r.center();
    QPolygonF points;
    if (arrow == Qt::RightArrow || arrow == Qt::LeftArrow) {
        const qreal hw = qMin(maxHalfMinor, r.width() * 0.25);
        const qreal hh = qMin(maxHalfMajor, r.height() * 0.36);
        const qreal dir = (arrow == Qt::RightArrow) ? 1.0 : -1.0;
        points << QPointF(c.x() - dir * hw, c.y() - hh)
               << QPointF(c.x() + dir * hw, c.y())
               << QPointF(c.x() - dir * hw, c.y() + hh);
    } else {
        const qreal hw = qMin(maxHalfMajor, r.width() * 0.35);
        const qreal hh = qMin(maxHalfMinor, r.height() * 0.28);
        const qreal dir = (arrow == Qt::DownArrow) ? 1.0 : -1.0;
        points << QPointF(c.x() - hw, c.y() - dir * hh)
               << QPointF(c.x(), c.y() + dir * hh)
               << QPointF(c.x() + hw, c.y() - dir * hh);
    }
    painter.drawPolyline(points);
    painter.restore();
}

inline QColor indicatorStrokeColor(const QStyleOption *option, const QWidget *widget, bool isMenu) {
    const auto spec = activeThemeSpec();
    if (!option || !(option->state & QStyle::State_Enabled)) {
        if (option) {
            const QColor disabled = option->palette.color(QPalette::Disabled, QPalette::Text);
            if (disabled.isValid())
                return disabled;
        }
        return QColor(spec.colors.textDisabled);
    }
    if (isMenu && (option->state & QStyle::State_Selected)) {
        if (widget && widget->objectName() == QLatin1String("toolbarPopup") && !spec.isDark) {
            return QColor(spec.colors.toolbarPopupSelectedFg);
        }
        return QColor(spec.colors.menuPopupSelectedFg);
    }
    return QColor(spec.isDark ? spec.colors.textMuted : spec.colors.textSecondary);
}

inline bool drawIndicatorPrimitive(QStyle::PrimitiveElement element, const QStyleOption *option,
                                   QPainter *painter, const QWidget *widget) {
    if (!option || !painter)
        return false;
    const bool isMenu = qobject_cast<const QMenu *>(widget) != nullptr;
    switch (element) {
    case QStyle::PE_IndicatorArrowRight:
        drawChevron(*painter, option->rect, indicatorStrokeColor(option, widget, isMenu), Qt::RightArrow, 4.0, 2.3);
        return true;
    case QStyle::PE_IndicatorArrowLeft:
        drawChevron(*painter, option->rect, indicatorStrokeColor(option, widget, isMenu), Qt::LeftArrow, 4.0, 2.3);
        return true;
    case QStyle::PE_IndicatorArrowDown:
        drawChevron(*painter, option->rect, indicatorStrokeColor(option, widget, isMenu), Qt::DownArrow, 3.5, 1.8);
        return true;
    case QStyle::PE_IndicatorArrowUp:
        drawChevron(*painter, option->rect, indicatorStrokeColor(option, widget, isMenu), Qt::UpArrow, 3.5, 1.8);
        return true;
    case QStyle::PE_IndicatorSpinUp:
        drawChevron(*painter, option->rect, indicatorStrokeColor(option, widget, false), Qt::UpArrow, 2.6, 1.4);
        return true;
    case QStyle::PE_IndicatorSpinDown:
        drawChevron(*painter, option->rect, indicatorStrokeColor(option, widget, false), Qt::DownArrow, 2.6, 1.4);
        return true;
    case QStyle::PE_IndicatorMenuCheckMark: {
        const QRectF r(option->rect);
        if (!r.isValid() || r.width() < 6 || r.height() < 6)
            return false;
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(QPen(indicatorStrokeColor(option, widget, isMenu), 1.6, Qt::SolidLine,
                             Qt::RoundCap, Qt::RoundJoin));
        const QPointF c = r.center();
        const qreal s = qMin(1.0, qMin(r.width(), r.height()) / 12.0);
        QPolygonF check;
        check << QPointF(c.x() - 3.6 * s, c.y() + 0.2 * s)
              << QPointF(c.x() - 0.9 * s, c.y() + 2.8 * s)
              << QPointF(c.x() + 4.0 * s, c.y() - 2.6 * s);
        painter->drawPolyline(check);
        painter->restore();
        return true;
    }
    case QStyle::PE_IndicatorBranch: {
        if (!(option->state & QStyle::State_Children))
            return true;
        const auto &c = activeThemeSpec().colors;
        QColor stroke;
        if (!(option->state & QStyle::State_Enabled))
            stroke = QColor(c.textDisabled);
        else if (option->state & QStyle::State_Selected)
            stroke = QColor(c.textSelected);
        else if (option->state & QStyle::State_MouseOver)
            stroke = QColor(c.textPrimary);
        else
            stroke = QColor(c.textSecondary);
        const bool open = (option->state & QStyle::State_Open) != 0;
        const Qt::ArrowType arrow = open ? Qt::DownArrow
                                         : (option->direction == Qt::RightToLeft ? Qt::LeftArrow : Qt::RightArrow);
        drawChevron(*painter, option->rect, stroke, arrow, 3.5, open ? 1.8 : 2.1);
        return true;
    }
    case QStyle::PE_FrameTabBarBase: {
        const auto &c = activeThemeSpec().colors;
        painter->fillRect(option->rect, QColor(c.bgCanvas));
        painter->setPen(QColor(c.borderSubtle));
        painter->drawLine(option->rect.bottomLeft(), option->rect.bottomRight());
        return true;
    }
    default:
        return false;
    }
}

inline bool resolveMenuStyleHint(QStyle::StyleHint hint, int &value) {
    switch (hint) {
    case QStyle::SH_Menu_SloppySubMenus:
        value = 1;
        return true;
    case QStyle::SH_Menu_SubMenuPopupDelay:
        value = 60;
        return true;
    case QStyle::SH_Menu_SubMenuSloppyCloseTimeout:
        value = 160;
        return true;
    case QStyle::SH_Menu_SubMenuSloppySelectOtherActions:
        value = 1;
        return true;
    case QStyle::SH_Menu_SubMenuUniDirection:
        value = 1;
        return true;
    case QStyle::SH_Menu_SubMenuUniDirectionFailCount:
        value = 0;
        return true;
    default:
        return false;
    }
}

class ChromeStyle : public QProxyStyle {
public:
    ChromeStyle() {
        if (const auto *base = baseStyle())
            setObjectName(base->objectName());
    }
    int styleHint(StyleHint hint, const QStyleOption *option = nullptr, const QWidget *widget = nullptr,
                  QStyleHintReturn *result = nullptr) const override {
        int value = 0;
        if (resolveMenuStyleHint(hint, value))
            return value;
        return QProxyStyle::styleHint(hint, option, widget, result);
    }
    void drawPrimitive(PrimitiveElement element, const QStyleOption *option, QPainter *painter,
                       const QWidget *widget = nullptr) const override {
        if (drawIndicatorPrimitive(element, option, painter, widget))
            return;
        QProxyStyle::drawPrimitive(element, option, painter, widget);
    }
};

struct SubsequenceMatch {
    bool matched = false;
    int tier = 0;         // 4=exact, 3=prefix, 2=substring, 1=subsequence
    bool literal = true;  // true if matched without stripping '_' separators
    int boundaryHits = 0; // hits at index 0, after separator, or camelCase boundary
    int span = 0;         // matched character span length (smaller is tighter)
    int firstPos = 0;     // earliest matched index (smaller is better)
};

SubsequenceMatch matchSubsequenceQuery(const QString &haystack, const QString &query,
                                       bool ignoreUnderscore = false);
bool isBetterSubsequenceMatch(const SubsequenceMatch &a, const SubsequenceMatch &b);

class Select : public QComboBox {
public:
    enum class SearchMode { Auto, Always, Never };
    explicit Select(QWidget *parent = nullptr);
    void enableTextFilter();
    void setSearchMode(SearchMode mode);
    SearchMode searchMode() const { return searchMode_; }
    void setPopupOnFocus(bool enabled);
    bool popupOnFocus() const { return popupOnFocus_; }
    virtual void setSearchPlaceholder(const QString &text);
    void showPopup() override;
    void hidePopup() override;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void paintEvent(QPaintEvent *event) override {
        QStyleOptionComboBox option;
        initStyleOption(&option);
        if (property("elideCurrentText").toBool() && !isEditable()) {
            QPainter painter(this);
            style()->drawComplexControl(QStyle::CC_ComboBox, &option, &painter, this);
            const auto label =
                style()->subControlRect(QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxEditField, this);
            const int iconWidth = option.currentIcon.isNull() ? 0 : option.iconSize.width() + 4;
            option.currentText =
                fontMetrics().elidedText(option.currentText, Qt::ElideRight, qMax(0, label.width() - iconWidth - 2));
            style()->drawControl(QStyle::CE_ComboBoxLabel, &option, &painter, this);
        } else {
            QComboBox::paintEvent(event);
        }
        const auto rect = style()->subControlRect(QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxArrow, this);
        QStyleOption arrowOpt;
        arrowOpt.rect = rect;
        arrowOpt.state = isEnabled() ? QStyle::State_Enabled : QStyle::State_None;
        QPainter painter(this);
        const auto spec = activeThemeSpec();
        drawChevron(painter, rect, isEnabled()
                        ? QColor(spec.isDark ? spec.colors.textMuted : spec.colors.textSecondary)
                        : QColor(spec.colors.textDisabled),
                    Qt::DownArrow, 3.5, 1.75);
    }

protected:
    bool isPopupCurrentlyOpen() const;

private:
    bool usesSearchablePopup() const;
    bool hasPopupCandidates() const;
    void maybeOpenPopupOnFocus(bool requireFocus = true);
    void ensureSearchPopup();
    void layoutSearchPopup(bool fitWidth = true);
    void selectSearchRow(const QModelIndex &index);

    SearchMode searchMode_ = SearchMode::Auto;
    bool popupOnFocus_ = false;
    QString searchPlaceholder_;
    QPointer<QLineEdit> focusPopupEditor_;
    QElapsedTimer popupClosedTimer_;
    QFrame *searchPopup_ = nullptr;
    QLineEdit *searchInput_ = nullptr;
    QListView *searchList_ = nullptr;
    QLabel *searchEmpty_ = nullptr;
    QSortFilterProxyModel *searchFilter_ = nullptr;
};
class ContextSelect : public Select {
public:
    enum class View { List, Tree, FieldList };
    explicit ContextSelect(QWidget *parent = nullptr, View view = View::List);

    std::function<void()> opening;
    void setSearchPlaceholder(const QString &text) override;
    void setNamesCopyable(bool copyable);
    void addTreeItem(const QIcon &, const QString &label, const QString &path, const QString &id,
                     const QString &parentId, const QString &detail = {}, bool showIcon = true);
    void setGroupedPopupFooter(QWidget *footer);
    QSize sizeHint() const override;
    void refreshDisplay();
    void showPopup() override;
    void hidePopup() override;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void updatePopupModel();
    void refreshLabel();
    void layoutPopup(bool fitWidth = true);
    void selectRow(const QModelIndex &index);

    QFrame *popup_;
    QLineEdit *search_;
    QAbstractItemView *options_;
    QTreeView *tree_;
    QStandardItemModel *treeModel_;
    QLabel *empty_;
    class OptionFilter;
    OptionFilter *filter_;
    QWidget *footer_ = nullptr;
};
class DecimalInput : public QDoubleSpinBox {
public:
    using QDoubleSpinBox::QDoubleSpinBox;
};
class NumberInput : public QSpinBox {
public:
    using QSpinBox::QSpinBox;
};
class CheckBox : public QCheckBox {
public:
    using QCheckBox::QCheckBox;
};
class RadioButton : public QRadioButton {
public:
    using QRadioButton::QRadioButton;
};
class PushButton : public QPushButton {
public:
    using QPushButton::QPushButton;
};
class Dialog : public QDialog {
public:
    explicit Dialog(QWidget *parent = nullptr) : QDialog(parent) { setMinimumWidth(490); }
};
class DatabaseErrorDialog final : public Dialog {
    QPlainTextEdit *details_;
    QLabel *titleLabel_, *copiedHint_;

    static QPixmap errorIcon() {
        const auto c = activeThemeSpec().colors;
        QPixmap tile(76, 76);
        tile.setDevicePixelRatio(2);
        tile.fill(Qt::transparent);
        QPainter painter(&tile);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(c.badgeProdBg));
        painter.drawRoundedRect(QRectF(0, 0, 38, 38), 9, 9);
        painter.setPen(QPen(QColor(c.danger), 1.75, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.setBrush(Qt::NoBrush);
        QPainterPath outline;
        outline.moveTo(17, 10.5);
        outline.quadTo(19, 7, 21, 10.5);
        outline.lineTo(29.5, 25);
        outline.quadTo(31.2, 28, 27.5, 28);
        outline.lineTo(10.5, 28);
        outline.quadTo(6.8, 28, 8.5, 25);
        outline.closeSubpath();
        painter.drawPath(outline);
        painter.drawLine(QPointF(19, 15.5), QPointF(19, 20.5));
        painter.drawPoint(QPointF(19, 24));
        return tile;
    }

public:
    explicit DatabaseErrorDialog(QWidget *parent) : Dialog(parent) {
        setObjectName("databaseErrorDialog");
        setWindowModality(Qt::NonModal);
        setWindowFlag(Qt::WindowContextHelpButtonHint, false);
        resize(620, 320);
        setMinimumSize(490, 250);
        const auto spec = activeThemeSpec();
        const auto &c = spec.colors;
        const auto &ed = spec.editor;
        setStyleSheet(QStringLiteral(R"(
            QDialog#databaseErrorDialog { color:%1; background:%2; }
            QWidget#databaseErrorHeader, QWidget#databaseErrorBody { background:%2; }
            QLabel#databaseErrorTitle { font-size:16px; font-weight:600; color:%1; background:transparent; border:0; }
            QLabel#databaseErrorSubtitle { font-size:12px; color:%3; background:transparent; border:0; }
            QLabel#databaseErrorCopied { font-size:12px; color:%4; background:transparent; border:0; }
            QPlainTextEdit#databaseErrorDetails {
                background:%5; border:1px solid %6; border-radius:7px;
                padding:10px 12px; color:%1;
                selection-background-color:%7; selection-color:%8;
            }
            QWidget#databaseErrorFooter { background:%9; border-top:1px solid %6; }
            QDialog#databaseErrorDialog QPushButton {
                background:%2; border:1px solid %10; border-radius:6px;
                min-height:20px; min-width:64px; padding:5px 14px; color:%1;
            }
            QDialog#databaseErrorDialog QPushButton:hover { background:%11; border-color:%12; }
            QDialog#databaseErrorDialog QPushButton:pressed { background:%13; }
            QDialog#databaseErrorDialog QPushButton:focus { border:2px solid %12; padding:4px 13px; }
            QDialog#databaseErrorDialog QPushButton[primary="true"] {
                background:%14; border-color:%14; color:white;
            }
            QDialog#databaseErrorDialog QPushButton[primary="true"]:hover {
                background:%15; border-color:%15;
            }
        )")
                          .arg(c.textPrimary, c.bgSurface, c.textSecondary, c.accentText,
                               c.bgCanvas, c.borderSubtle, ed.selectionBg, ed.selectionFg,
                               c.bgPanelHeader, c.border, c.bgHover, c.borderFocus,
                               c.bgPressed, c.accent, c.accentHover));

        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(0);

        auto *header = new QWidget(this);
        header->setObjectName("databaseErrorHeader");
        auto *heading = new QHBoxLayout(header);
        heading->setContentsMargins(20, 16, 20, 12);
        heading->setSpacing(12);
        auto *artwork = new QLabel(header);
        artwork->setPixmap(errorIcon());
        heading->addWidget(artwork, 0, Qt::AlignTop);

        auto *titleColumn = new QVBoxLayout;
        titleColumn->setSpacing(2);
        titleLabel_ = new QLabel(header);
        titleLabel_->setObjectName("databaseErrorTitle");
        titleLabel_->setTextFormat(Qt::PlainText);
        titleLabel_->setWordWrap(true);
        auto *subtitle = new QLabel("操作未能完成，可查看下方详细信息或复制完整错误。", header);
        subtitle->setObjectName("databaseErrorSubtitle");
        subtitle->setTextFormat(Qt::PlainText);
        subtitle->setWordWrap(true);
        titleColumn->addWidget(titleLabel_);
        titleColumn->addWidget(subtitle);
        heading->addLayout(titleColumn, 1);
        layout->addWidget(header);

        auto *body = new QWidget(this);
        body->setObjectName("databaseErrorBody");
        auto *bodyLayout = new QVBoxLayout(body);
        bodyLayout->setContentsMargins(20, 0, 20, 16);
        details_ = new QPlainTextEdit(body);
        details_->setObjectName("databaseErrorDetails");
        details_->setAccessibleName("错误详情");
        details_->setReadOnly(true);
        details_->setLineWrapMode(QPlainTextEdit::WidgetWidth);
        details_->setMinimumHeight(110);
        bodyLayout->addWidget(details_, 1);
        layout->addWidget(body, 1);

        auto *footer = new QWidget(this);
        footer->setObjectName("databaseErrorFooter");
        footer->setAttribute(Qt::WA_StyledBackground);
        auto *actions = new QHBoxLayout(footer);
        actions->setContentsMargins(16, 11, 16, 11);
        actions->setSpacing(10);
        auto *copy = new PushButton("复制完整错误", footer);
        copy->setObjectName("copyDatabaseError");
        copy->setAutoDefault(false);
        copiedHint_ = new QLabel("已复制", footer);
        copiedHint_->setObjectName("databaseErrorCopied");
        copiedHint_->setTextFormat(Qt::PlainText);
        copiedHint_->hide();
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok, footer);
        if (auto *ok = buttons->button(QDialogButtonBox::Ok)) {
            ok->setText("确定");
            ok->setProperty("primary", true);
            ok->setDefault(true);
        }
        actions->addWidget(copy);
        actions->addWidget(copiedHint_);
        actions->addStretch();
        actions->addWidget(buttons);
        layout->addWidget(footer);

        connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
        connect(this, &QDialog::finished, this, [this] {
            details_->clear();
            copiedHint_->hide();
        });
        connect(copy, &QPushButton::clicked, this, [this] {
            QApplication::clipboard()->setText(details_->toPlainText());
            copiedHint_->show();
        });
    }

    void setError(const QString &title, const QString &detail) {
        const QString translatedTitle = quesail::trText(title);
        setWindowTitle(translatedTitle);
        titleLabel_->setText(translatedTitle);
        copiedHint_->hide();
        details_->setPlainText(translateErrorText(detail));
        details_->moveCursor(QTextCursor::Start);
    }
};
class FormButtons : public QDialogButtonBox {
public:
    explicit FormButtons(QWidget *parent = nullptr) : QDialogButtonBox(Save | Cancel, parent) {
        button(Save)->setText("保存");
        button(Save)->setDefault(true);
        button(Save)->setProperty("primary", true);
        button(Cancel)->setText("取消");
    }
};
class ContextMenu : public QMenu {
public:
    explicit ContextMenu(QWidget *parent = nullptr) : QMenu(parent) {
        setMinimumWidth(200);
        setSeparatorsCollapsible(true);
        setToolTipsVisible(false);
    }
    void execAt(const QPoint &globalPosition, QWidget *anchor, bool fitScreen = false) {
        auto position = globalPosition;
        const auto *screen = QGuiApplication::screenAt(position);
        if (!screen && anchor)
            screen = anchor->screen();
        if (!screen)
            screen = QGuiApplication::primaryScreen();
        if (screen) {
            const auto available = screen->availableGeometry().adjusted(4, 4, -4, -4);
            if (fitScreen) {
                const auto preferred = sizeHint();
                const bool useColumns =
                    preferred.height() > available.height() || actions().size() * 22 > available.height();
                if (useColumns) {
                    auto *columnStyle = new ColumnStyle;
                    columnStyle->setParent(this);
                    setStyle(columnStyle);
                }
            }
            const auto menuSize = sizeHint();
            position.setX(qBound(available.left(), position.x(),
                                 qMax(available.left(), available.right() - menuSize.width() + 1)));
            position.setY(qBound(available.top(), position.y(),
                                 qMax(available.top(), available.bottom() - menuSize.height() + 1)));
        }
        exec(position);
    }

private:
    class ColumnStyle final : public QProxyStyle {
    public:
        ColumnStyle() : QProxyStyle(QStyleFactory::create("Fusion")) {}
        int styleHint(StyleHint hint, const QStyleOption *option, const QWidget *widget,
                      QStyleHintReturn *result) const override {
            if (hint == SH_Menu_Scrollable)
                return 0;
            int value = 0;
            if (resolveMenuStyleHint(hint, value))
                return value;
            return QProxyStyle::styleHint(hint, option, widget, result);
        }
        void drawPrimitive(PrimitiveElement element, const QStyleOption *option, QPainter *painter,
                           const QWidget *widget = nullptr) const override {
            if (drawIndicatorPrimitive(element, option, painter, widget))
                return;
            QProxyStyle::drawPrimitive(element, option, painter, widget);
        }
    };
};
class ObjectTree : public QTreeWidget {
public:
    using QTreeWidget::indexFromItem;
    using QTreeWidget::itemFromIndex;
    using QTreeWidget::QTreeWidget;
    void afterDoubleClick(QTreeWidgetItem *item, std::function<void(QTreeWidgetItem *)> action) {
        if (!handlingDoubleClick_) {
            action(item);
            return;
        }
        const QPersistentModelIndex index = indexFromItem(item);
        afterRelease_ = [this, index, action = std::move(action)] {
            if (index.isValid())
                action(itemFromIndex(index));
        };
    }

protected:
    void mousePressEvent(QMouseEvent *event) override {
        afterRelease_ = {};
        QTreeWidget::mousePressEvent(event);
    }
    void mouseDoubleClickEvent(QMouseEvent *event) override {
        afterRelease_ = {};
        handlingDoubleClick_ = event->button() == Qt::LeftButton;
        QTreeWidget::mouseDoubleClickEvent(event);
        handlingDoubleClick_ = false;
    }
    void mouseReleaseEvent(QMouseEvent *event) override {
        const bool context = event->button() == Qt::RightButton
#ifdef Q_OS_MACOS
                             || (event->button() == Qt::LeftButton && event->modifiers().testFlag(Qt::MetaModifier))
#endif
            ;
        QTreeWidget::mouseReleaseEvent(event);
        // Tab changes and credential dialogs can move focus. Run them after
        // the double-click gesture has delivered its final release.
        if (event->button() == Qt::LeftButton && afterRelease_) {
            QTimer::singleShot(0, this, std::move(afterRelease_));
            afterRelease_ = {};
        }
        // Some native/assisted input paths deliver a secondary mouse click
        // without a QContextMenuEvent. Use the same viewport coordinates on
        // every platform; consume the later native event to avoid two menus.
        if (context && contextMenuPolicy() == Qt::CustomContextMenu && viewport()->rect().contains(event->pos())) {
            event->accept();
            const auto point = event->pos();
            QTimer::singleShot(0, this, [this, point] {
                if (isVisible() && contextMenuPolicy() == Qt::CustomContextMenu)
                    emit customContextMenuRequested(point);
            });
        }
    }
    bool viewportEvent(QEvent *event) override {
        if (event->type() == QEvent::ContextMenu && contextMenuPolicy() == Qt::CustomContextMenu) {
            // QAbstractScrollArea can emit the custom menu signal directly for
            // a viewport event. Mouse releases already queue that signal.
            contextMenuEvent(static_cast<QContextMenuEvent *>(event));
            return true;
        }
        return QTreeWidget::viewportEvent(event);
    }
    void contextMenuEvent(QContextMenuEvent *event) override {
        if (contextMenuPolicy() != Qt::CustomContextMenu) {
            QTreeWidget::contextMenuEvent(event);
            return;
        }
        if (event->reason() == QContextMenuEvent::Keyboard)
            showKeyboardMenu();
        event->accept();
    }
    void keyPressEvent(QKeyEvent *event) override {
        if (event->key() == Qt::Key_Menu ||
            (event->key() == Qt::Key_F10 && event->modifiers().testFlag(Qt::ShiftModifier))) {
            showKeyboardMenu();
            event->accept();
            return;
        }
        QTreeWidget::keyPressEvent(event);
    }

private:
    bool handlingDoubleClick_ = false;
    std::function<void()> afterRelease_;
    void showKeyboardMenu() {
        emit customContextMenuRequested(currentItem() ? visualItemRect(currentItem()).center() : QPoint(8, 8));
    }
};
template <typename View> class DeferredItemView : public View {
public:
    using View::View;

    void afterDoubleClick(const QModelIndex &item, std::function<void(const QModelIndex &)> action) {
        if (!handlingDoubleClick_) {
            action(item);
            return;
        }
        const QPersistentModelIndex index(item);
        afterRelease_ = [this, index, action = std::move(action)] {
            if (this->isVisible() && index.isValid())
                action(index);
        };
    }

protected:
    void mousePressEvent(QMouseEvent *event) override {
        afterRelease_ = {};
        View::mousePressEvent(event);
    }

    void mouseDoubleClickEvent(QMouseEvent *event) override {
        afterRelease_ = {};
        handlingDoubleClick_ = event->button() == Qt::LeftButton;
        View::mouseDoubleClickEvent(event);
        handlingDoubleClick_ = false;
    }

    void mouseReleaseEvent(QMouseEvent *event) override {
        View::mouseReleaseEvent(event);
        if (event->button() == Qt::LeftButton && afterRelease_) {
            QTimer::singleShot(0, this, std::move(afterRelease_));
            afterRelease_ = {};
        }
    }

private:
    bool handlingDoubleClick_ = false;
    std::function<void()> afterRelease_;
};

using ObjectList = DeferredItemView<QListView>;

class ObjectGrid : public DeferredItemView<QTableView> {
public:
    explicit ObjectGrid(QWidget *parent = nullptr) : DeferredItemView<QTableView>(parent) {
        if (auto *header = horizontalHeader())
            header->setHighlightSections(false);
    }
    bool isEditingCell() const { return state() == QAbstractItemView::EditingState; }

protected:
    void mouseReleaseEvent(QMouseEvent *event) override {
        const bool context = event->button() == Qt::RightButton
#ifdef Q_OS_MACOS
                             || (event->button() == Qt::LeftButton && event->modifiers().testFlag(Qt::MetaModifier))
#endif
            ;
        DeferredItemView<QTableView>::mouseReleaseEvent(event);
        if (context && contextMenuPolicy() == Qt::CustomContextMenu && viewport()->rect().contains(event->pos())) {
            event->accept();
            const auto point = event->pos();
            QTimer::singleShot(0, this, [this, point] {
                if (isVisible() && contextMenuPolicy() == Qt::CustomContextMenu)
                    emit customContextMenuRequested(point);
            });
        }
    }
    bool viewportEvent(QEvent *event) override {
        if (event->type() == QEvent::ContextMenu && contextMenuPolicy() == Qt::CustomContextMenu) {
            contextMenuEvent(static_cast<QContextMenuEvent *>(event));
            return true;
        }
        return QTableView::viewportEvent(event);
    }
    void contextMenuEvent(QContextMenuEvent *event) override {
        if (contextMenuPolicy() != Qt::CustomContextMenu) {
            QTableView::contextMenuEvent(event);
            return;
        }
        if (event->reason() == QContextMenuEvent::Keyboard)
            showKeyboardMenu();
        event->accept();
    }
    void keyPressEvent(QKeyEvent *event) override {
        if (event->key() == Qt::Key_Menu ||
            (event->key() == Qt::Key_F10 && event->modifiers().testFlag(Qt::ShiftModifier))) {
            showKeyboardMenu();
            event->accept();
            return;
        }
        QTableView::keyPressEvent(event);
    }

private:
    void showKeyboardMenu() {
        emit customContextMenuRequested(currentIndex().isValid() ? visualRect(currentIndex()).center() : QPoint(8, 8));
    }
};
struct ThemePalette {
    QString bgCanvas, bgSurface, bgSubtle, bgHover, bgSelected;
    QString border, borderFocus;
    QString textPrimary, textSecondary, textMuted;
    QString accent, accentHover, danger, warning, success;
    QString badgeProdBg, badgeProdFg;
    QString badgeStagingBg, badgeStagingFg;
    QString badgeTestBg, badgeTestFg;
    QString badgeDevBg, badgeDevFg;
};

inline ThemePalette themePaletteFromSpec(const quesail::ThemeSpec &spec) {
    const auto &c = spec.colors;
    return {
        c.bgCanvas, c.bgSurface, c.bgSubtle, c.bgHover, c.bgSelected,
        c.border, c.borderFocus,
        c.textPrimary, c.textSecondary, c.textMuted,
        c.accent, c.accentHover, c.danger, c.warning, c.success,
        c.badgeProdBg, c.badgeProdFg,
        c.badgeStagingBg, c.badgeStagingFg,
        c.badgeTestBg, c.badgeTestFg,
        c.badgeDevBg, c.badgeDevFg,
    };
}

inline ThemePalette themePalette(ThemeMode mode) {
    const auto active = activeThemeSpec();
    if ((mode == ThemeMode::Dark) == active.isDark)
        return themePaletteFromSpec(active);
    return themePaletteFromSpec(quesail::themeSpecById(
        mode == ThemeMode::Dark ? QStringLiteral("dark") : QStringLiteral("light")));
}

inline QString menuStyleSheet(const quesail::ThemeSpec &spec) {
    const auto &c = spec.colors;
    const int basePx = currentUiFontSizePx();
    return QStringLiteral(
               "QMenu { background:%1; border:1px solid %2; border-radius:%3px; padding:5px; font-size:%11px; color:%4; }\n"
               "QMenu::item { padding:4px 26px 4px 10px; margin:1px 0px; border-radius:5px; color:%4; }\n"
               "QMenu::item:selected { background:%5; color:%6; }\n"
               "QMenu::item:disabled { color:%7; }\n"
               "QMenu::item:disabled:selected { background:transparent; color:%7; }\n"
               "QMenu::right-arrow { width:10px; height:10px; subcontrol-origin:padding; subcontrol-position:right center; right:7px; }\n"
               "QMenu::indicator { width:14px; height:14px; }\n"
               "QMenu::separator { height:1px; background:%8; margin:5px 8px; }\n"
               "QMenu#toolbarPopup { background:transparent; border:1px solid transparent; padding:6px; font-size:%12px; }\n"
               "QMenu#toolbarPopup::item { color:%4; border-radius:5px; padding:6px 24px 6px 10px; margin:1px 0px; }\n"
               "QMenu#toolbarPopup::item:selected { background:%9; color:%10; }\n"
               "QMenu#toolbarPopup::item:disabled { color:%7; }\n"
               "QMenu#toolbarPopup::item:disabled:selected { background:transparent; color:%7; }\n"
               "QMenu#navSearchOptionsMenu { background:transparent; border:1px solid transparent; padding:4px; font-size:%13px; color:%4; }\n"
               "QMenu#navSearchOptionsMenu::item { color:%4; border-radius:4px; padding:3px 16px 3px 8px; margin:0px; }\n"
               "QMenu#navSearchOptionsMenu::item:selected { background:%9; color:%10; }\n"
               "QMenu#navSearchOptionsMenu::item:disabled { color:%7; }\n"
               "QMenu#navSearchOptionsMenu::item:disabled:selected { background:transparent; color:%7; }\n"
               "QMenu#navSearchOptionsMenu::indicator { width:12px; height:12px; }\n"
               "QMenu#navSearchOptionsMenu::separator { height:1px; background:%8; margin:3px 6px; }")
        .arg(c.menuPopupBg, c.border)
        .arg(popupCornerRadius)
        .arg(c.textPrimary, c.menuPopupSelectedBg, c.menuPopupSelectedFg, c.textDisabled,
             c.borderSubtle, c.toolbarPopupSelectedBg, c.toolbarPopupSelectedFg)
        .arg(basePx + 1)
        .arg(basePx)
        .arg(qMax(10, basePx - 1));
}

inline QString menuStyleSheet(ThemeMode mode) {
    const auto active = activeThemeSpec();
    if ((mode == ThemeMode::Dark) == active.isDark)
        return menuStyleSheet(active);
    return menuStyleSheet(quesail::themeSpecById(
        mode == ThemeMode::Dark ? QStringLiteral("dark") : QStringLiteral("light")));
}

inline QLabel *makeBadgeLabel(const QString &text, const QString &kind, QWidget *parent = nullptr) {
    const auto p = themePalette(currentThemeMode());
    QString bg = p.bgSubtle, fg = p.textSecondary, border = p.border;
    if (kind == QLatin1String("prod") || kind == QLatin1String("danger")) {
        bg = p.badgeProdBg;
        fg = p.badgeProdFg;
        border = fg;
    } else if (kind == QLatin1String("staging")) {
        bg = p.badgeStagingBg;
        fg = p.badgeStagingFg;
        border = fg;
    } else if (kind == QLatin1String("test") || kind == QLatin1String("warning")) {
        bg = p.badgeTestBg;
        fg = p.badgeTestFg;
        border = fg;
    } else if (kind == QLatin1String("dev") || kind == QLatin1String("success")) {
        bg = p.badgeDevBg;
        fg = p.badgeDevFg;
        border = fg;
    }
    auto *label = new QLabel(text, parent);
    label->setProperty("badgeKind", kind);
    label->setStyleSheet(QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %3; "
                                        "border-radius:9px; padding:1px 8px; font-size:11px; font-weight:600; }")
                             .arg(bg, fg, border));
    return label;
}

inline void styleCardPanel(QFrame *frame, ThemeMode mode = currentThemeMode()) {
    if (!frame)
        return;
    const auto p = themePalette(mode);
    frame->setFrameShape(QFrame::StyledPanel);
    frame->setProperty("cardPanel", true);
    frame->setStyleSheet(QStringLiteral("QFrame[cardPanel=\"true\"] { background:%1; border:1px solid %2; "
                                        "border-radius:8px; }")
                             .arg(p.bgSurface, p.border));
}

inline void applyTheme(QWidget *widget, const quesail::ThemeSpec &spec);

inline QPalette buildThemePalette(const quesail::ThemeSpec &spec) {
    const auto &c = spec.colors;
    QPalette pal = QApplication::style() ? QApplication::style()->standardPalette() : QPalette();
    const QColor canvas(c.bgCanvas);
    const QColor surface(c.bgSurface);
    const QColor hover(c.bgHover);
    const QColor selected(c.bgSelected);
    const QColor textPrimary(c.textPrimary);
    const QColor textMuted(c.textMuted);
    const QColor textDisabled(c.textDisabled);
    const QColor textSelected(c.textSelected);
    const QColor border(c.border);
    const QColor borderSubtle(c.borderSubtle);
    const QColor accentText(c.accentText);

    for (QPalette::ColorGroup group : {QPalette::Active, QPalette::Inactive, QPalette::Disabled}) {
        const QColor &fg = (group == QPalette::Disabled) ? textDisabled : textPrimary;
        pal.setColor(group, QPalette::Window, canvas);
        pal.setColor(group, QPalette::WindowText, fg);
        pal.setColor(group, QPalette::Base, surface);
        pal.setColor(group, QPalette::AlternateBase, canvas);
        pal.setColor(group, QPalette::Text, fg);
        pal.setColor(group, QPalette::PlaceholderText, textMuted);
        pal.setColor(group, QPalette::Button, surface);
        pal.setColor(group, QPalette::ButtonText, fg);
        pal.setColor(group, QPalette::Highlight, selected);
        pal.setColor(group, QPalette::HighlightedText, textSelected);
        pal.setColor(group, QPalette::Link, accentText);
        pal.setColor(group, QPalette::Mid, border);
        pal.setColor(group, QPalette::Midlight, borderSubtle);
        pal.setColor(group, QPalette::Dark, border);
        pal.setColor(group, QPalette::Light, hover);
        pal.setColor(group, QPalette::ToolTipBase, surface);
        pal.setColor(group, QPalette::ToolTipText, textPrimary);
        pal.setColor(group, QPalette::BrightText, textSelected);
    }
    return pal;
}

namespace detail {
struct ThemeRefreshEntry {
    QPointer<QWidget> owner;
    std::function<void()> refresh;
};

inline std::vector<ThemeRefreshEntry> &themeRefreshRegistry() {
    static std::vector<ThemeRefreshEntry> entries;
    return entries;
}
} // namespace detail

inline void bindThemeRefresh(QWidget *owner, std::function<void()> refresh) {
    if (!owner || !refresh)
        return;
    refresh();
    auto &entries = detail::themeRefreshRegistry();
    entries.erase(std::remove_if(entries.begin(), entries.end(), [owner](const detail::ThemeRefreshEntry &entry) {
        return entry.owner.isNull() || entry.owner == owner;
    }), entries.end());
    entries.push_back({QPointer<QWidget>(owner), std::move(refresh)});
}

inline void notifyThemeRefreshes() {
    static bool notifying = false;
    if (notifying)
        return;
    notifying = true;
    auto &entries = detail::themeRefreshRegistry();
    entries.erase(std::remove_if(entries.begin(), entries.end(), [](const detail::ThemeRefreshEntry &entry) {
        return entry.owner.isNull();
    }), entries.end());
    const auto snapshot = entries;
    for (const auto &entry : snapshot) {
        if (!entry.owner.isNull() && entry.refresh)
            entry.refresh();
    }
    notifying = false;
}

inline QString themeCacheKey(const quesail::ThemeSpec &spec) {
    const auto &c = spec.colors;
    const auto &ed = spec.editor;
    QString key;
    key.reserve(512);
    key += spec.id;
    key += spec.isDark ? QLatin1String("|D|") : QLatin1String("|L|");
    key += currentUiFontFamily();
    key += QLatin1Char('|');
    key += QString::number(currentUiFontSizePx());
    key += QLatin1Char('|');
    for (const QString *tok : {
             &c.bgCanvas, &c.bgSurface, &c.bgSubtle, &c.bgHover, &c.border, &c.textPrimary,
             &c.textSecondary, &c.textMuted, &c.accent, &c.accentHover, &c.borderFocus,
             &c.bgSelected, &c.bgToolbar, &c.textDisabled, &c.bgDisabled, &c.borderSubtle,
             &c.accentDisabledBg, &c.accentDisabledFg, &c.textSelected, &c.accentSoft,
             &c.accentBorder, &c.accentText, &c.danger, &c.dangerHover, &c.tabSelectedText,
             &c.tabSelectedBorder, &c.borderToolbar, &c.bgPressed, &c.tabInactiveBg,
             &c.bgPanelHeader, &c.scrollTrack, &c.scrollHandle, &c.menuPopupBg,
             &c.menuPopupSelectedBg, &c.menuPopupSelectedFg, &c.toolbarPopupSelectedBg,
             &c.toolbarPopupSelectedFg, &ed.background, &ed.foreground, &ed.selectionBg,
             &ed.selectionFg}) {
        key += *tok;
        key += QLatin1Char(';');
    }
    return key;
}

void installSelectableTipLabelsFilter(QApplication *app);

inline void applyTheme(QWidget *widget, const quesail::ThemeSpec &spec) {
    struct CachedThemeAssets {
        QString css;
        QPalette pal;
    };
    static QHash<QString, CachedThemeAssets> cache;
    const int basePx = currentUiFontSizePx();
    const QString cacheKey = themeCacheKey(spec);
    auto it = cache.constFind(cacheKey);
    if (it == cache.constEnd()) {
        const auto menuCss = menuStyleSheet(spec);
        const QString fontCss = resolvedUiFontFamilyCss(currentUiFontFamily());
        const auto &c = spec.colors;
        const auto &ed = spec.editor;
        CachedThemeAssets assets;
        assets.css = (QStringLiteral(R"(
        QMainWindow, QDialog { background:%2; color:%7; }
        QWidget { font-family:%42; font-size:%39px; color:%7; }
        QToolButton, QPushButton { padding:4px 9px; border:1px solid transparent; border-radius:4px; background:transparent; color:%7; }
        QToolButton:hover, QPushButton:hover { background:%5; border-color:%6; }
        QToolButton:disabled, QPushButton:disabled { color:%15; }
        QToolButton#runQuery { background:%10; color:white; padding:4px 14px; }
        QToolButton#runQuery:hover { background:%11; }
        QToolButton#runQuery:disabled { background:%18; color:%19; }
        QToolButton#stopQuery { color:%24; }
        QToolButton#stopQuery:disabled { color:%15; }
        QLineEdit, QComboBox, QSpinBox, QDoubleSpinBox, QDateEdit, QTimeEdit, QDateTimeEdit { border:1px solid %6; border-radius:4px; background:%3; color:%7; padding:3px 7px; min-height:18px; }
        QLineEdit:focus, QComboBox:focus, QSpinBox:focus, QDoubleSpinBox:focus, QDateEdit:focus, QTimeEdit:focus, QDateTimeEdit:focus { border-color:%12; }
        QFrame[unifiedSearchBox="true"] { background:%3; border:1px solid %6; border-radius:5px; min-height:24px; }
        QFrame[unifiedSearchBox="true"][searchFocused="true"] { border-color:%12; }
        QFrame[unifiedSearchBox="true"][filterActive="true"] { border-color:%22; }
        QFrame[unifiedSearchBox="true"] QLineEdit, QFrame[unifiedSearchBox="true"] QLineEdit:focus { border:0; background:transparent; color:%7; padding:2px 2px; min-height:18px; }
        QFrame[unifiedSearchBox="true"] QToolButton#navSearchOptions { border:1px solid transparent; border-radius:4px; padding:1px 5px; min-height:18px; color:%8; background:transparent; }
        QFrame[unifiedSearchBox="true"] QToolButton#navSearchOptions:hover, QFrame[unifiedSearchBox="true"] QToolButton#navSearchOptions:open { background:%5; border-color:%6; color:%7; }
        QFrame[unifiedSearchBox="true"] QToolButton#navSearchOptions[optionsActive="true"] { background:%21; border-color:%22; color:%23; font-weight:600; }
        QFrame[unifiedSearchBox="true"] QToolButton#navSearchOptions::menu-indicator { image:none; width:0px; height:0px; }
        QSpinBox, QDoubleSpinBox, QDateEdit, QTimeEdit, QDateTimeEdit { padding-right:22px; }
        QSpinBox::up-button, QSpinBox::down-button, QDoubleSpinBox::up-button, QDoubleSpinBox::down-button, QDateEdit::up-button, QDateEdit::down-button, QTimeEdit::up-button, QTimeEdit::down-button, QDateTimeEdit::up-button, QDateTimeEdit::down-button { subcontrol-origin:border; width:20px; border:0; background:transparent; }
        QSpinBox::up-button, QDoubleSpinBox::up-button, QDateEdit::up-button, QTimeEdit::up-button, QDateTimeEdit::up-button { subcontrol-position:top right; }
        QSpinBox::down-button, QDoubleSpinBox::down-button, QDateEdit::down-button, QTimeEdit::down-button, QDateTimeEdit::down-button { subcontrol-position:bottom right; }
        QSpinBox::up-arrow, QDoubleSpinBox::up-arrow, QDateEdit::up-arrow, QTimeEdit::up-arrow, QDateTimeEdit::up-arrow { image:url(:/action-icons/chevron-up.png); width:9px; height:9px; }
        QSpinBox::down-arrow, QDoubleSpinBox::down-arrow, QDateEdit::down-arrow, QTimeEdit::down-arrow, QDateTimeEdit::down-arrow { image:url(:/action-icons/chevron-down.png); width:9px; height:9px; }
        QComboBox { padding-right:25px; }
        QComboBox:editable { padding:3px 0px 3px 7px; }
        QComboBox QLineEdit, QComboBox QLineEdit:focus, QComboBox QLineEdit:disabled { border:0; border-radius:0; background:transparent; padding:0; min-height:0; }
        QComboBox QLineEdit:disabled { color:%15; }
        QLineEdit QToolButton, QLineEdit QToolButton:hover, QLineEdit QToolButton:pressed { padding:0; border:0; border-radius:0; background:transparent; }
        QComboBox::drop-down { subcontrol-origin:border; subcontrol-position:top right; border:0; width:24px; background:transparent; }
        QComboBox::down-arrow { image:none; width:0; height:0; }
        QComboBox QAbstractItemView { background:%3; color:%7; border:1px solid %6; selection-background-color:%13; selection-color:%20; }
        QCheckBox, QRadioButton { spacing:6px; color:%7; }
        QCheckBox:disabled, QRadioButton:disabled { color:%15; }
        QCheckBox::indicator { width:12px; height:12px; border:1px solid %9; border-radius:3px; background:%3; }
        QCheckBox::indicator:hover, QCheckBox::indicator:focus { border-color:%12; background:%5; }
        QCheckBox::indicator:checked { background:%10; border-color:%10; image:url(:/connection/icons/check.png); }
        QCheckBox::indicator:checked:hover { background:%11; border-color:%11; }
        QCheckBox::indicator:disabled { background:%16; border-color:%6; }
        QCheckBox::indicator:checked:disabled { background:%18; border-color:%18; image:url(:/connection/icons/check.png); }
        QTableView::indicator, QTableWidget::indicator, QTreeView::indicator, QTreeWidget::indicator, QListView::indicator, QListWidget::indicator { width:12px; height:12px; border:1px solid %9; border-radius:3px; background:%3; }
        QTableView::indicator:hover, QTableWidget::indicator:hover, QTreeView::indicator:hover, QTreeWidget::indicator:hover, QListView::indicator:hover, QListWidget::indicator:hover { border-color:%12; background:%5; }
        QTableView::indicator:checked, QTableWidget::indicator:checked, QTreeView::indicator:checked, QTreeWidget::indicator:checked, QListView::indicator:checked, QListWidget::indicator:checked { background:%10; border-color:%10; image:url(:/connection/icons/check.png); }
        QTableView::indicator:checked:hover, QTableWidget::indicator:checked:hover, QTreeView::indicator:checked:hover, QTreeWidget::indicator:checked:hover, QListView::indicator:checked:hover, QListWidget::indicator:checked:hover { background:%11; border-color:%11; }
        QTableView::indicator:disabled, QTableWidget::indicator:disabled, QTreeView::indicator:disabled, QTreeWidget::indicator:disabled, QListView::indicator:disabled, QListWidget::indicator:disabled { background:%16; border-color:%6; }
        QTableView::indicator:checked:disabled, QTableWidget::indicator:checked:disabled, QTreeView::indicator:checked:disabled, QTreeWidget::indicator:checked:disabled, QListView::indicator:checked:disabled, QListWidget::indicator:checked:disabled { background:%18; border-color:%18; image:url(:/connection/icons/check.png); }
        QRadioButton::indicator { width:12px; height:12px; border:1px solid %9; border-radius:7px; background:%3; }
        QRadioButton::indicator:hover, QRadioButton::indicator:focus { border-color:%12; background:%5; }
        QRadioButton::indicator:checked { width:6px; height:6px; border:4px solid %10; border-radius:7px; background:%3; }
        QRadioButton::indicator:disabled { background:%16; border-color:%6; }
        QRadioButton::indicator:checked:disabled { width:6px; height:6px; border:4px solid %18; border-radius:7px; background:%16; }
        )") + QStringLiteral(R"(
        QGroupBox { border:1px solid %6; border-radius:6px; margin-top:8px; padding-top:10px; color:%8; }
        QGroupBox::title { subcontrol-origin:margin; left:10px; padding:0 4px; }
        QTreeView, QTreeWidget, QListWidget, QListView { border:0; background:%4; alternate-background-color:%3; color:%7; outline:0; }
        QTreeView::item, QTreeWidget::item, QListWidget::item, QListView::item { padding:2px 3px; }
        QTreeView::item:selected, QTreeView::item:selected:!active, QTreeWidget::item:selected, QTreeWidget::item:selected:!active, QListWidget::item:selected, QListWidget::item:selected:!active, QListView::item:selected, QListView::item:selected:!active { background:%13; color:%20; }
        QTreeView::item:hover, QTreeWidget::item:hover, QListWidget::item:hover, QListView::item:hover { background:%5; }
        QListWidget[categoryList="true"] { border:1px solid %6; background:%4; color:%7; }
        QListWidget[categoryList="true"]::item { padding:12px 10px; }
        QListWidget[categoryList="true"]::item:selected { background:%13; color:%20; }
        QTabWidget::tab-bar { alignment:left; }
        QToolButton#closeWorkspaceTab { font-size:%40px; min-width:14px; padding:0px 2px; margin:0px; }
        QWidget#globalToolbar { background:%14; border-bottom:1px solid %28; }
        QWidget[compactToolbar="true"] QToolButton, QWidget[compactToolbar="true"] QPushButton { padding:4px 4px; }
        QWidget#globalToolbar QToolButton { border-radius:6px; min-width:38px; padding:4px 4px; }
        QWidget#globalToolbar QToolButton[categorySelected="true"] { background:%5; border-color:%6; color:%7; }
        QWidget#globalToolbar QToolButton:hover { background:%5; border-color:%6; }
        QToolButton[toolbarMenu="true"] { border-radius:6px; padding-left:9px; padding-right:22px; }
        QWidget[compactToolbar="true"] QToolButton[toolbarMenu="true"] { padding-left:4px; padding-right:18px; }
        QWidget#globalToolbar QToolButton[toolbarMenu="true"] { padding-right:18px; }
        QToolButton[toolbarMenu="true"]:pressed, QToolButton[toolbarMenu="true"]:open { background:%21; border-color:%22; }
        QToolButton::menu-indicator { width:10px; height:10px; subcontrol-origin:padding; subcontrol-position:right center; right:5px; }
        QToolButton[toolbarMenu="true"]::menu-indicator { width:10px; height:10px; subcontrol-origin:padding; subcontrol-position:right center; right:6px; }
        QToolButton#openModels::menu-indicator { subcontrol-position:right bottom; right:8px; bottom:6px; }
        QToolButton#queryToolbarMore { background:%2; border:1px solid %6; }
        QToolButton#queryToolbarMore:hover, QToolButton#queryToolbarMore:open { background:%5; border-color:%22; }
        QWidget#queryToolbar QToolButton#runQuery { padding:4px 7px; }
        QWidget#queryViewToolbar QToolButton:checked { background:%5; border-color:%6; color:%7; }
        QWidget#resultHeader QToolButton:checked, QWidget#dataToolbar QToolButton:checked { background:%5; border-color:%6; color:%7; }
        QToolButton[primary="true"] { background:%10; color:white; }
        QToolButton[primary="true"]:disabled { background:%18; color:%19; }
        QDialog QPushButton, QDialogButtonBox QPushButton { background:%3; border:1px solid %6; border-radius:6px; min-height:20px; padding:5px 14px; color:%7; }
        QDialog QPushButton:hover, QDialogButtonBox QPushButton:hover { background:%5; border-color:%12; }
        QDialog QPushButton:pressed, QDialogButtonBox QPushButton:pressed { background:%29; }
        QDialog QPushButton:focus, QDialogButtonBox QPushButton:focus { border-color:%12; }
        QDialog QPushButton:disabled, QDialogButtonBox QPushButton:disabled { background:%16; border-color:%17; color:%15; }
        QPushButton[primary="true"], QDialog QPushButton[primary="true"] { background:%10; border-color:%10; color:white; }
        QPushButton[primary="true"]:hover, QDialog QPushButton[primary="true"]:hover { background:%11; border-color:%11; }
        QPushButton[primary="true"]:disabled, QDialog QPushButton[primary="true"]:disabled { background:%18; border-color:%18; color:%19; }
        QDialog QPushButton[destructive="true"], QPushButton[destructive="true"] { background:%24; border-color:%24; color:white; }
        QDialog QPushButton[destructive="true"]:hover, QPushButton[destructive="true"]:hover { background:%25; border-color:%25; }
        QDialog QPushButton[destructive="true"]:disabled, QPushButton[destructive="true"]:disabled { background:%16; border-color:%17; color:%15; }
        QDialog QListWidget, QDialog QListView, QDialog QTreeView, QDialog QTreeWidget, QDialog QTableView, QDialog QTableWidget { background:%3; alternate-background-color:%2; color:%7; border:1px solid %17; border-radius:6px; outline:0; }
        QDialog QListWidget::item, QDialog QListView::item, QDialog QTreeView::item, QDialog QTreeWidget::item { padding:4px 6px; border-radius:4px; }
        QDialog QListWidget::item:selected, QDialog QListWidget::item:selected:!active, QDialog QListView::item:selected, QDialog QListView::item:selected:!active, QDialog QTreeView::item:selected, QDialog QTreeView::item:selected:!active, QDialog QTreeWidget::item:selected, QDialog QTreeWidget::item:selected:!active { background:%13; color:%20; }
        QDialog QTabWidget::pane { border:1px solid %17; border-radius:6px; background:%3; }
        QLineEdit:disabled, QComboBox:disabled, QSpinBox:disabled, QDoubleSpinBox:disabled, QDateEdit:disabled, QTimeEdit:disabled, QDateTimeEdit:disabled { background:%16; color:%15; }
        %1
        QTabWidget::pane { border:0; background:%3; }
        QTabBar { background:transparent; border:0; }
        QTabBar::tab { background:%30; color:%8; padding:5px 12px; border-right:1px solid %17; min-width:65px; }
        QTabBar::tab:selected { background:%3; color:%26; border-top:2px solid %27; padding-top:3px; }
        QTabBar#workspaceTabBar[compactWorkspaceTabs="true"]::tab { padding:3px 6px; min-width:22px; }
        QTabBar#workspaceTabBar[compactWorkspaceTabs="true"]::tab:selected { padding-top:1px; }
        QToolButton#workspaceNewTab, QToolButton#workspaceTabPicker { padding:3px 5px; }
        )") + QStringLiteral(R"(
        QPlainTextEdit { background:%31; color:%32; border:0; selection-background-color:%33; selection-color:%34; padding:10px 4px; }
        QDialog QPlainTextEdit { background:%2; color:%7; border:1px solid %17; border-radius:6px; padding:8px 10px; }
        QPlainTextEdit[multiLineInput="true"], QDialog QPlainTextEdit[multiLineInput="true"] { background:%3; color:%7; border:1px solid %6; border-radius:4px; padding:5px 7px; }
        QPlainTextEdit[multiLineInput="true"]:focus, QDialog QPlainTextEdit[multiLineInput="true"]:focus { border-color:%12; }
        QPlainTextEdit[sqlTextViewport="true"], QDialog QPlainTextEdit[sqlTextViewport="true"] { background:%31; color:%32; border:0; padding:0; margin:0; }
        QTableView, QTableWidget { background:%3; alternate-background-color:%2; color:%7; border:0; gridline-color:%17; selection-background-color:%33; selection-color:%34; }
        QTableView::item:selected:!active, QTableWidget::item:selected:!active { background:%13; color:%20; }
        QHeaderView { background:%35; color:%8; border:0; }
        QHeaderView::section { background:%35; color:%8; border:0; border-right:1px solid %17; border-bottom:1px solid %6; padding:4px 7px; }
        QHeaderView::section:horizontal:checked { background:%35; color:%8; font-weight:normal; }
        QHeaderView::section:vertical:checked { background:%33; color:%34; font-weight:600; }
        QTableView QTableCornerButton::section, QTableWidget QTableCornerButton::section { background:%35; border:0; border-right:1px solid %17; border-bottom:1px solid %6; }
        QAbstractScrollArea::corner { background:%36; border:0; }
        QToolTip { background:%3; color:%7; border:1px solid %6; padding:4px 7px; border-radius:4px; }
        QProgressBar { border:1px solid %6; border-radius:6px; background:%4; color:%7; text-align:center; min-height:14px; }
        QProgressBar::chunk { background:%10; border-radius:5px; }
        QSplitter::handle { background:%17; width:1px; height:1px; }
        QSplitter::handle:horizontal { width:1px; }
        QSplitter::handle:vertical { height:1px; }
        QSplitter::handle:hover { background:%12; }
        QLabel[sqlSeverity="error"] { color:%24; font-weight:600; }
        QLabel[sqlSeverity="warning"] { color:%38; }
        QStatusBar { background:%35; border-top:1px solid %6; color:%8; }
        QStatusBar::item { border:0; }
        QLabel#muted { color:%9; }
        QLabel#brand { font-size:%41px; font-weight:600; letter-spacing:-0.2px; }
        QLabel#sectionTitle { font-weight:600; }
        QWidget#appHeader { background:%3; border-bottom:1px solid %17; }
        QWidget#queryViewToolbar, QWidget#objectsToolbar, QWidget#queryToolbar, QWidget#tableToolbar, QWidget#dataToolbar, QWidget#dataFilterToolbar, QWidget#erToolbar, QWidget#erViewToolbar, QWidget#dictionaryHeader, QWidget#resultHeader { background:%35; border-bottom:1px solid %17; }
        QWidget#dataFooter, QWidget#dictionaryFooter, QWidget#dictionaryZoomBar, QWidget#queryResultFooter { background:%35; border-top:1px solid %17; }
        QWidget#queryResultEditToolbar { background:%35; border-bottom:1px solid %17; }
        QWidget#queryResultStatusStrip { background:%4; border-top:1px solid %17; }
        QLabel#querySelectionSummary, QLabel#queryFilteredResultCount, QLabel#queryResultEditStatus, QLabel#queryResultRowCount, QLabel#queryResultPageProgress { color:%9; background:transparent; }
        QLabel#erStatus { background:%35; border-top:1px solid %17; color:%9; }
        QToolButton[dictionaryThemeTile="true"] { background:%3; border:1px solid %6; border-radius:7px; padding:10px; color:%7; }
        QToolButton[dictionaryThemeTile="true"]:hover { background:%5; border-color:%12; }
        QToolButton[dictionaryThemeTile="true"]:checked { background:%13; border:2px solid %10; color:%27; }
        QLabel#dataTransactionStatus { background:%4; color:%9; border-top:1px solid %17; padding:4px 10px; }
        QWidget#snippetMetadata { background:%2; border-bottom:1px solid %17; }
        QWidget#snippetEditorToolbar { background:%35; border-bottom:1px solid %17; }
        QWidget#snippetDatabaseScope { background:%30; border:1px solid %6; border-radius:5px; }
        QLabel#snippetFieldLabel { font-weight:600; color:%8; }
        QLabel#snippetEditorHint { color:%9; border-bottom:1px solid %17; }
        QWidget#snippetEditorToolbar QToolButton:checked { background:%21; border-color:%22; color:%23; }
        QFrame#objectBrowserDetails, QWidget#dictionaryInspector { background:%4; border-left:1px solid %17; }
        QLabel#objectInspectorName { font-size:%40px; font-weight:650; color:%7; }
        QLabel#objectInspectorScope, QLabel#objectDefinitionStatus, QLabel#objectPropertyKey { color:%8; }
        QLabel#objectPropertySection { font-weight:650; color:%26; padding-top:6px; }
        QScrollBar:vertical { width:7px; background:%36; }
        QScrollBar::handle:vertical { background:%37; min-height:28px; border-radius:2px; margin:1px; }
        QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height:0; }
        QScrollBar:horizontal { height:7px; background:%36; }
        QScrollBar::handle:horizontal { background:%37; min-width:28px; border-radius:2px; margin:1px; }
        QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width:0; }
    )")).arg(menuCss, c.bgCanvas, c.bgSurface, c.bgSubtle, c.bgHover, c.border,
                                      c.textPrimary, c.textSecondary, c.textMuted, c.accent, c.accentHover,
                                      c.borderFocus, c.bgSelected, c.bgToolbar, c.textDisabled, c.bgDisabled,
                                      c.borderSubtle, c.accentDisabledBg, c.accentDisabledFg, c.textSelected,
                                      c.accentSoft, c.accentBorder, c.accentText, c.danger, c.dangerHover,
                                      c.tabSelectedText, c.tabSelectedBorder, c.borderToolbar, c.bgPressed)
                                      .arg(c.tabInactiveBg, ed.background, ed.foreground, ed.selectionBg,
                                           ed.selectionFg, c.bgPanelHeader, c.scrollTrack, c.scrollHandle, c.warning)
                                      .arg(basePx)
                                      .arg(basePx + 3)
                                      .arg(basePx + 6)
                                      .arg(fontCss);
        assets.pal = buildThemePalette(spec);
        it = cache.insert(cacheKey, std::move(assets));
    }
    if (auto *app = qobject_cast<QApplication *>(QCoreApplication::instance())) {
        installSelectableTipLabelsFilter(app);
        if (app->property("_quesailAppliedThemeKey").toString() != cacheKey) {
            app->setProperty("_quesailAppliedThemeKey", cacheKey);
            QFont appFont = app->font();
            const QString preferredFamily = currentUiFontFamily().trimmed();
            if (!preferredFamily.isEmpty()) {
                appFont.setFamily(preferredFamily);
            } else {
#ifdef Q_OS_WIN
                appFont.setFamily(QStringLiteral("Microsoft YaHei UI"));
#elif defined(Q_OS_MACOS)
                appFont.setFamily(QStringLiteral("PingFang SC"));
#else
                appFont.setFamily(QStringLiteral("Noto Sans CJK SC"));
#endif
            }
            appFont.setPixelSize(basePx);
            app->setFont(appFont);
            app->setPalette(it->pal);
            app->setStyleSheet(it->css);
            syncNativeAppAppearance(spec);
        }
    }
    if (widget && widget->property("_quesailAppliedThemeKey").toString() != cacheKey) {
        widget->setProperty("_quesailAppliedThemeKey", cacheKey);
        widget->setProperty("quesailThemeId", spec.id);
        widget->setPalette(it->pal);
        widget->setStyleSheet(it->css);
    }
    if (widget) {
        syncNativeWindowTitleBar(widget->window(), spec);
    }
}

inline void applyTheme(QWidget *widget, ThemeMode mode) {
    const auto active = activeThemeSpec();
    if ((mode == ThemeMode::Dark) == active.isDark) {
        applyTheme(widget, active);
        return;
    }
    applyTheme(widget, quesail::themeSpecById(
        mode == ThemeMode::Dark ? QStringLiteral("dark") : QStringLiteral("light")));
}

inline void applyTheme(QWidget *widget) {
    applyTheme(widget, activeThemeSpec());
}
} // namespace quesail::ui
